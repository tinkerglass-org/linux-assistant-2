/* SPDX-License-Identifier: GPL-3.0-only */
/* Derived from bridge/shim.c of https://github.com/zoladkow/dji-linux-assistant (GPLv3), changed December 2026. */
/*
 * Replacement for the libusb0_dji.dll of DJI Assistant 2. The original needs a Windows kernel driver;
 * this one passes the usb_* calls to dji-usb-bridge. It has only the functions that the app uses.
 */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "firmware.h"
#include "protocol.h"
#include "usb_abi.h"

#define API __declspec(dllexport) __cdecl
#define POOL_SIZE 64

typedef struct {
	struct usb_device *device;
	uint32_t id; /* the bridge's number for it */
} usb_dev_handle;

struct transfer {
	usb_dev_handle *handle;
	uint32_t endpoint;
	uint32_t id;
	int submitted;
};

static CRITICAL_SECTION lock; /* pool, bus */
static SOCKET pool[POOL_SIZE];
static int pool_count;
static uint64_t client;
static struct usb_bus bus = {.dirname = "bus-0"};
static volatile LONG hide_devices;
static char last_error[128] = "no error";

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
	(void)reserved;
	if (reason == DLL_PROCESS_ATTACH) {
		LARGE_INTEGER now;
		DisableThreadLibraryCalls(instance);
		InitializeCriticalSection(&lock);
		QueryPerformanceCounter(&now);
		client = (uint64_t)GetCurrentProcessId() << 40 ^ (uint64_t)now.QuadPart;
	}
	return TRUE;
}

static int check(int ret, const char *what)
{
	if (ret < 0)
		snprintf(last_error, sizeof last_error, "%s: error %d", what, -ret);
	return ret;
}

/* ---- connection to the bridge ---- */

static int send_all(SOCKET s, const void *data, uint32_t n)
{
	for (const char *p = data; n;) {
		int k = send(s, p, (int)n, 0);
		if (k <= 0)
			return -1;
		p += k;
		n -= k;
	}
	return 0;
}

static int recv_all(SOCKET s, void *data, uint32_t n)
{
	for (char *p = data; n;) {
		int k = recv(s, p, (int)n, 0);
		if (k <= 0)
			return -1;
		p += k;
		n -= k;
	}
	return 0;
}

static SOCKET get_connection(void)
{
	static int wsa_started;
	SOCKET s = INVALID_SOCKET;
	struct bridge_hello hello = {.client = client};
	struct sockaddr_in addr = {.sin_family = AF_INET};
	char port[16], token[BRIDGE_TOKEN_LEN + 1];
	int one = 1;

	EnterCriticalSection(&lock);
	if (!wsa_started) {
		WSADATA w;
		wsa_started = !WSAStartup(MAKEWORD(2, 2), &w);
	}
	if (pool_count)
		s = pool[--pool_count];
	LeaveCriticalSection(&lock);
	if (s != INVALID_SOCKET)
		return s;

	if (!GetEnvironmentVariableA(BRIDGE_ENV_PORT, port, sizeof port) ||
	    GetEnvironmentVariableA(BRIDGE_ENV_TOKEN, token, sizeof token) != BRIDGE_TOKEN_LEN)
		return INVALID_SOCKET; /* not started through the bridge */
	memcpy(hello.token, token, BRIDGE_TOKEN_LEN);
	addr.sin_port = htons((u_short)atoi(port));
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	s = socket(AF_INET, SOCK_STREAM, 0);
	if (s == INVALID_SOCKET)
		return s;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
	if (connect(s, (struct sockaddr *)&addr, sizeof addr) || send_all(s, &hello, sizeof hello)) {
		closesocket(s);
		return INVALID_SOCKET;
	}
	return s;
}

/* Every request has a connection to itself while it runs, so a waiting read never holds up a write. */
static int request(struct bridge_request q, const void *in, void *out, uint32_t max)
{
	struct bridge_response r;
	SOCKET s = get_connection();

	if (s == INVALID_SOCKET)
		return -WIN_EIO;
	if (send_all(s, &q, sizeof q) || (q.len && send_all(s, in, q.len)) || recv_all(s, &r, sizeof r) ||
	    r.len > max || (r.len && recv_all(s, out, r.len))) {
		/* Not repeated: the bridge may already have sent the data to the device. */
		closesocket(s);
		EnterCriticalSection(&lock);
		while (pool_count)
			closesocket(pool[--pool_count]);
		LeaveCriticalSection(&lock);
		return -WIN_EIO;
	}
	EnterCriticalSection(&lock);
	if (pool_count < POOL_SIZE) {
		pool[pool_count++] = s;
		s = INVALID_SOCKET;
	}
	LeaveCriticalSection(&lock);
	if (s != INVALID_SOCKET)
		closesocket(s);
	return r.ret;
}

#define REQUEST(...) request((struct bridge_request){__VA_ARGS__}, NULL, NULL, 0)

/* ---- noticing that a device was plugged in, removed or restarted ---- */

/*
 * The app looks for devices only when Windows tells its hidden window that the hardware changed. Wine
 * does not do that for our device, so a thread watches the bridge's list and does.
 */
static void announce_change(void)
{
	for (HWND w = NULL; (w = FindWindowExW(NULL, w, L"DevFinderMgrClass", NULL));) {
		DWORD pid = 0;
		GetWindowThreadProcessId(w, &pid);
		if (pid == GetCurrentProcessId())
			PostMessageW(w, WM_DEVICECHANGE, 7 /* DBT_DEVNODES_CHANGED */, 0);
	}
}

/* Bus and address of the first device, 0: there is none, or no bridge. */
static uint32_t first_device(void)
{
	struct bridge_device d[BRIDGE_MAX_DEVICES];
	int n = request((struct bridge_request){.op = OP_LIST}, NULL, d, sizeof d);
	return n > 0 ? (uint32_t)(d[0].bus << 8 | d[0].address) : 0;
}

static DWORD WINAPI watch_devices(void *arg)
{
	uint32_t before = first_device();
	int repeat = 0;

	(void)arg;
	for (;;) {
		Sleep(500);
		uint32_t now = first_device();
		if (now != before) {
			if (now && before) {
				/*
				 * Restarted so fast that we never saw it gone. The app would take it for
				 * the same device and keep its dead handle: show it no device for a moment.
				 */
				InterlockedExchange(&hide_devices, 1);
				announce_change();
				Sleep(1500);
				InterlockedExchange(&hide_devices, 0);
			}
			before = now;
			announce_change();
			repeat = 6; /* once more after 3 s; Windows sends several of these, too */
		} else if (repeat && !--repeat) {
			announce_change();
		}
	}
	return 0;
}

/* ---- devices ---- */

API void usb_init(void)
{
	static LONG started;
	if (InterlockedExchange(&started, 1))
		return;
	firmware_redirect();
	HANDLE thread = CreateThread(NULL, 0, watch_devices, NULL, 0, NULL);
	if (thread)
		CloseHandle(thread);
}

API void usb_set_debug(int level)
{
	(void)level;
}

API char *usb_strerror(void)
{
	return last_error;
}

API const int *usb_get_version(void)
{
	static const int version[8] = {1, 2, 6, 0, 1, 2, 6, 0}; /* DLL, driver */
	return version;
}

API int usb_find_busses(void)
{
	static LONG found;
	return !InterlockedExchange(&found, 1);
}

API struct usb_bus *usb_get_busses(void)
{
	return &bus;
}

static int same_device(const struct usb_device *u, const struct bridge_device *d)
{
	return d->bus == (uint8_t)(uintptr_t)u->dev && d->address == u->devnum &&
	       !memcmp(d->device, u->desc, sizeof u->desc) &&
	       d->interface_[2] == u->config->interface_->altsetting->desc[2];
}

static struct usb_device *new_device(const struct bridge_device *d)
{
	struct {
		struct usb_device device;
		struct usb_config config;
		struct usb_interface interface_;
		struct usb_altsetting altsetting;
		struct usb_endpoint endpoint[BRIDGE_MAX_ENDPOINTS];
	} *m = calloc(1, sizeof *m);

	if (!m)
		return NULL;
	m->device.config = &m->config;
	m->config.interface_ = &m->interface_;
	m->interface_.altsetting = &m->altsetting;
	m->interface_.num_altsetting = 1;
	m->altsetting.endpoint = m->endpoint;
	memcpy(m->device.desc, d->device, sizeof d->device);
	memcpy(m->config.desc, d->config, sizeof d->config);
	memcpy(m->altsetting.desc, d->interface_, sizeof d->interface_);
	for (int i = 0; i < BRIDGE_MAX_ENDPOINTS; i++)
		memcpy(m->endpoint[i].desc, d->endpoint[i], sizeof d->endpoint[i]);
	snprintf(m->device.filename, sizeof m->device.filename, "\\\\.\\libusb0-%02x%02x%02x--0x%02x%02x-0x%02x%02x",
		 d->bus, d->address, d->interface_[2], d->device[9], d->device[8], d->device[11], d->device[10]);
	m->device.bus = &bus;
	m->device.devnum = d->address;
	m->device.dev = (void *)(uintptr_t)d->bus;
	return &m->device;
}

/*
 * The app keeps pointers to devices across scans. So devices that are still there keep their struct,
 * and removed ones are taken off the list but never freed.
 */
API int usb_find_devices(void)
{
	struct bridge_device found[BRIDGE_MAX_DEVICES];
	int known[BRIDGE_MAX_DEVICES] = {0};
	int changes = 0;
	int n = request((struct bridge_request){.op = OP_LIST}, NULL, found, sizeof found);

	if (n < 0 || hide_devices)
		n = 0;
	EnterCriticalSection(&lock);
	for (struct usb_device *u = bus.devices, *next; u; u = next) {
		int k = 0;
		next = u->next;
		while (k < n && !same_device(u, &found[k]))
			k++;
		if (k < n) {
			known[k] = 1;
			continue;
		}
		if (u->prev)
			u->prev->next = next;
		else
			bus.devices = next;
		if (next)
			next->prev = u->prev;
		changes++;
	}
	for (int k = 0; k < n; k++) {
		struct usb_device *u = known[k] ? NULL : new_device(&found[k]);
		if (!u)
			continue;
		u->next = bus.devices;
		if (u->next)
			u->next->prev = u;
		bus.devices = u;
		changes++;
	}
	LeaveCriticalSection(&lock);
	return changes;
}

/* ---- handles ---- */

API usb_dev_handle *usb_open(struct usb_device *device)
{
	if (!device)
		return NULL;
	int id = check(REQUEST(OP_OPEN, (uint32_t)(uintptr_t)device->dev << 8 | device->devnum), "usb_open");
	if (id < 0)
		return NULL;
	usb_dev_handle *h = calloc(1, sizeof *h);
	if (!h) {
		REQUEST(OP_CLOSE, id);
		return NULL;
	}
	h->device = device;
	h->id = id;
	return h;
}

API int usb_close(usb_dev_handle *h)
{
	if (!h)
		return -WIN_EINVAL;
	int ret = REQUEST(OP_CLOSE, h->id);
	free(h);
	return check(ret, "usb_close");
}

/*
 * Linux has already set the only configuration there is. Setting it again would reset the interfaces
 * that the network and storage drivers use.
 */
API int usb_set_configuration(usb_dev_handle *h, int configuration)
{
	return check(h && configuration == 1 ? 0 : -WIN_EINVAL, "usb_set_configuration");
}

API int usb_claim_interface(usb_dev_handle *h, int interface_)
{
	return check(h ? REQUEST(OP_CLAIM, h->id, interface_) : -WIN_EINVAL, "usb_claim_interface");
}

API int usb_release_interface(usb_dev_handle *h, int interface_)
{
	return check(h ? REQUEST(OP_RELEASE, h->id, interface_) : -WIN_EINVAL, "usb_release_interface");
}

/* ---- transfers ---- */

API int usb_bulk_read(usb_dev_handle *h, int endpoint, char *data, int size, int timeout)
{
	if (!h || size < 0)
		return -WIN_EINVAL;
	if (size > (int)BRIDGE_MAX_DATA)
		size = BRIDGE_MAX_DATA;
	struct bridge_request q = {OP_READ, h->id, endpoint | 0x80, size, timeout, 0};
	return check(request(q, NULL, data, size), "usb_bulk_read");
}

API int usb_bulk_write(usb_dev_handle *h, int endpoint, const char *data, int size, int timeout)
{
	if (!h || size < 0 || size > (int)BRIDGE_MAX_DATA)
		return -WIN_EINVAL;
	struct bridge_request q = {OP_WRITE, h->id, endpoint & 0x7f, 0, timeout, size};
	return check(request(q, data, NULL, 0), "usb_bulk_write");
}

API int usb_bulk_setup_async(usb_dev_handle *h, void **context, unsigned char endpoint)
{
	struct transfer *t = h ? calloc(1, sizeof *t) : NULL;
	*context = t;
	if (!t)
		return h ? -WIN_ENOMEM : -WIN_EINVAL;
	t->handle = h;
	t->endpoint = endpoint;
	return 0;
}

static void forget_transfer(struct transfer *t)
{
	if (t->submitted)
		REQUEST(OP_FREE, t->id);
	t->submitted = 0;
}

/* For writes only: the app reads with usb_bulk_read. */
API int usb_submit_async(void *context, char *data, int size)
{
	struct transfer *t = context;
	if (!t || size < 0 || size > (int)BRIDGE_MAX_DATA || t->endpoint & 0x80)
		return check(-WIN_EINVAL, "usb_submit_async");
	forget_transfer(t);
	struct bridge_request q = {OP_SUBMIT, t->handle->id, t->endpoint, 0, 0, size};
	int id = check(request(q, data, NULL, 0), "usb_submit_async");
	if (id < 0)
		return id;
	t->id = id;
	t->submitted = 1;
	return 0;
}

/* Cancels the transfer on timeout, as libusb-win32 does. */
API int usb_reap_async(void *context, int timeout)
{
	struct transfer *t = context;
	return check(t && t->submitted ? REQUEST(OP_REAP, t->id, timeout, 1) : -WIN_EINVAL, "usb_reap_async");
}

API int usb_free_async(void **context)
{
	if (!context || !*context)
		return -WIN_EINVAL;
	forget_transfer(*context);
	free(*context);
	*context = NULL;
	return 0;
}
