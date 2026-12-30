/* SPDX-License-Identifier: GPL-3.0-only */
/* Derived from bridge/shimtest.c of https://github.com/zoladkow/dji-linux-assistant (GPLv3), changed December 2026. */
/* Calls libusb0_dji.dll as DJI Assistant 2 does. Run it with `make test`. */
#include <windows.h>
#include <stdio.h>
#include "../src/usb_abi.h"

#define TIMEOUT (-116)
#define WRITES 2000
#define CHECK(x) \
	do { \
		if (!(x)) { \
			printf("FAIL line %d: %s (%s)\n", __LINE__, #x, usb_strerror()); \
			fflush(stdout); \
			ExitProcess(1); \
		} \
	} while (0)

typedef void handle;
void __cdecl usb_init(void);
char *__cdecl usb_strerror(void);
int __cdecl usb_find_busses(void);
int __cdecl usb_find_devices(void);
struct usb_bus *__cdecl usb_get_busses(void);
handle *__cdecl usb_open(struct usb_device *);
int __cdecl usb_close(handle *);
int __cdecl usb_set_configuration(handle *, int);
int __cdecl usb_claim_interface(handle *, int);
int __cdecl usb_release_interface(handle *, int);
int __cdecl usb_bulk_read(handle *, int, char *, int, int);
int __cdecl usb_bulk_write(handle *, int, const char *, int, int);
int __cdecl usb_bulk_setup_async(handle *, void **, unsigned char);
int __cdecl usb_submit_async(void *, char *, int);
int __cdecl usb_reap_async(void *, int);
int __cdecl usb_free_async(void **);

static handle *h;
static volatile LONG received, wrong;

static DWORD WINAPI read_everything(void *arg)
{
	static uint32_t data[0x8000];
	uint32_t expected = 0;
	(void)arg;
	for (int idle = 0; idle < 10;) {
		int n = usb_bulk_read(h, 0x85, (char *)data, sizeof data, 70);
		if (n == TIMEOUT) {
			idle++;
			continue;
		}
		if (n < 0 || n % 4) {
			wrong++;
			break;
		}
		idle = 0;
		for (int i = 0; i < n / 4; i++)
			wrong += data[i] != expected++;
		received += n;
	}
	return 0;
}

static int count_devices(void)
{
	int n = 0;
	usb_find_busses();
	usb_find_devices();
	for (struct usb_device *d = usb_get_busses()->devices; d; d = d->next)
		n++;
	return n;
}

/* Scans only when told to, like the window of the app. */
static int seen = -1;
static LRESULT CALLBACK window(HWND w, UINT message, WPARAM wp, LPARAM lp)
{
	if (message != WM_DEVICECHANGE || wp != 7)
		return DefWindowProcW(w, message, wp, lp);
	seen = count_devices();
	return 0;
}

static int wait_until_seen(int n)
{
	MSG m;
	for (DWORD start = GetTickCount(); seen != n && GetTickCount() - start < 8000; Sleep(20))
		while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE))
			DispatchMessageW(&m);
	return seen == n;
}

static struct usb_device *interface4(void)
{
	for (struct usb_device *d = usb_get_busses()->devices; d; d = d->next)
		if (d->config->interface_[0].altsetting[0].desc[2] == 4)
			return d;
	return NULL;
}

static void test_transfers(void)
{
	static uint32_t block[512];
	uint32_t k = 0;
	void *out;
	DWORD start;
	HANDLE reader;

	CHECK(!usb_bulk_setup_async(h, &out, 4));
	reader = CreateThread(NULL, 0, read_everything, NULL, 0, NULL);
	for (int i = 0; i < WRITES; i++) {
		for (int j = 0; j < 512; j++)
			block[j] = k++;
		CHECK(!usb_submit_async(out, (char *)block, sizeof block));
		CHECK(usb_reap_async(out, 150) == sizeof block);
	}
	WaitForSingleObject(reader, INFINITE);
	CHECK(received == WRITES * (LONG)sizeof block && !wrong);

	start = GetTickCount();
	CHECK(usb_bulk_read(h, 0x85, (char *)block, sizeof block, 100) == TIMEOUT);
	CHECK(GetTickCount() - start >= 80 && GetTickCount() - start < 1000);
	CHECK(!usb_submit_async(out, "STALL", 5) && usb_reap_async(out, 150) == TIMEOUT);
	CHECK(!usb_submit_async(out, "abcd", 4) && usb_reap_async(out, 150) == 4);
	CHECK(usb_bulk_read(h, 0x85, (char *)block, sizeof block, 500) == 4);
	CHECK(usb_bulk_write(h, 4, "efg", 3, 500) == 3);
	CHECK(usb_bulk_read(h, 0x85, (char *)block, sizeof block, 500) == 3 && !memcmp(block, "efg", 3));
	CHECK(!usb_submit_async(out, "STALL", 5) && !usb_free_async(&out) && !out);
	puts("transfers: ok");
}

static void test_replug(const char *how)
{
	struct usb_device *before = interface4();
	CHECK(usb_bulk_write(h, 4, how, (int)strlen(how), 500) == (int)strlen(how));
	CHECK(wait_until_seen(0));
	CHECK(wait_until_seen(5));
	CHECK(interface4() && interface4() != before && interface4()->devnum == before->devnum + 1);
	printf("%s: ok\n", how);
}

int main(void)
{
	WNDCLASSW class = {.lpfnWndProc = window, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"DevFinderMgrClass"};
	RegisterClassW(&class);
	CHECK(CreateWindowExW(0, class.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 1, 1, NULL, NULL, class.hInstance, NULL));

	usb_init();
	CHECK(count_devices() == 5);
	struct usb_device *first = usb_get_busses()->devices, *d = interface4();
	CHECK(d && d->desc[8] == 0xa3 && d->desc[9] == 0x2c);
	CHECK(d->config->interface_->altsetting->endpoint[1].desc[2] == 0x85);
	CHECK(count_devices() == 5 && usb_get_busses()->devices == first);

	CHECK((h = usb_open(d)) && !usb_set_configuration(h, 1) && !usb_claim_interface(h, 4));
	test_transfers();
	Sleep(700); /* let the DLL's watcher see the device once */
	test_replug("UNPLUG");
	test_replug("MOVE");
	CHECK(!usb_release_interface(h, 4) && !usb_close(h));
	puts("PASS");
	return 0;
}
