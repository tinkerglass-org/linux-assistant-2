/* SPDX-License-Identifier: GPL-3.0-only */
/* Derived from bridge/djibridged.c of https://github.com/zoladkow/dji-linux-assistant (GPLv3), changed December 2026. */
/*
 * dji-usb-bridge: gives libusb0_dji.dll (DJI Assistant 2 in Wine) access to the device through libusb.
 *
 * It starts the given program with a port and a secret token in the environment, serves it on
 * 127.0.0.1, and ends when the program does.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <libusb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "fake.h"
#include "protocol.h"

#define DJI_VENDOR_ID 0x2ca3
#define MAX_HANDLES 32
#define MAX_TRANSFERS 256
#define MAX_TIMEOUT_MS 5000 /* so that nothing blocks closing a handle for long */

struct handle {
	int used, closing;
	int refs; /* requests and transfers that still use it */
	int gone; /* already logged that the device is gone */
	uint32_t id;
	uint64_t client;
	libusb_device_handle *usb;
	int interface; /* claimed one, or -1 */
};

struct transfer {
	enum { FREE, READY, FREEING } state;
	int done;
	int waiting; /* threads in reap() */
	uint32_t id;
	uint64_t client;
	struct handle *handle;
	struct libusb_transfer *usb; /* NULL with the fake device */
	int ret;
};

static int fake;
static libusb_context *usb;
static char token[BRIDGE_TOKEN_LEN + 1];

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; /* everything below */
static pthread_cond_t changed;                           /* a transfer ended or a reference was dropped */
static struct handle handles[MAX_HANDLES];
static struct transfer transfers[MAX_TRANSFERS];
static struct {
	uint64_t id;
	int connections;
} clients[MAX_HANDLES];
static uint32_t next_id = 1;

__attribute__((format(printf, 1, 2))) static void say(const char *format, ...)
{
	struct timespec now;
	struct tm tm;
	char line[256];
	va_list args;

	clock_gettime(CLOCK_REALTIME, &now);
	localtime_r(&now.tv_sec, &tm);
	va_start(args, format);
	vsnprintf(line, sizeof line, format, args);
	va_end(args);
	fprintf(stderr, "dji-usb-bridge %02d:%02d:%02d.%03ld %s\n", tm.tm_hour, tm.tm_min, tm.tm_sec,
		now.tv_nsec / 1000000, line);
}

static int win_error(int libusb_error)
{
	switch (libusb_error) {
	case LIBUSB_SUCCESS:
		return 0;
	case LIBUSB_ERROR_TIMEOUT:
		return -WIN_ETIMEDOUT;
	case LIBUSB_ERROR_BUSY:
		return -WIN_EBUSY;
	case LIBUSB_ERROR_NO_MEM:
		return -WIN_ENOMEM;
	case LIBUSB_ERROR_INVALID_PARAM:
	case LIBUSB_ERROR_NOT_FOUND:
		return -WIN_EINVAL;
	default:
		return -WIN_EIO;
	}
}

static struct timespec deadline(unsigned ms)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	t.tv_sec += ms / 1000;
	t.tv_nsec += ms % 1000 * 1000000L;
	if (t.tv_nsec >= 1000000000L) {
		t.tv_sec++;
		t.tv_nsec -= 1000000000L;
	}
	return t;
}

/* ---- transfers to the device ---- */

static void LIBUSB_CALL transfer_done(struct libusb_transfer *u)
{
	struct transfer *t = u->user_data;

	pthread_mutex_lock(&lock);
	if (u->status == LIBUSB_TRANSFER_COMPLETED)
		t->ret = u->actual_length;
	else if (u->status == LIBUSB_TRANSFER_TIMED_OUT || u->status == LIBUSB_TRANSFER_CANCELLED)
		t->ret = -WIN_ETIMEDOUT;
	else
		t->ret = -WIN_EIO;
	if (t->ret < 0)
		say("write failed: status %d after %d of %d bytes", u->status, u->actual_length, u->length);
	t->done = 1;
	pthread_cond_broadcast(&changed);
	pthread_mutex_unlock(&lock);
}

/* With the lock held. Returns when libusb no longer uses the transfer. */
static void stop_transfer(struct transfer *t)
{
	if (t->done)
		return;
	if (t->usb) {
		libusb_cancel_transfer(t->usb);
		while (!t->done)
			pthread_cond_wait(&changed, &lock);
	} else {
		t->ret = -WIN_ETIMEDOUT;
		t->done = 1;
		pthread_cond_broadcast(&changed);
	}
}

/* With the lock held. */
static void free_transfer(struct transfer *t)
{
	t->state = FREEING; /* from here on find_transfer() does not return it */
	stop_transfer(t);
	while (t->waiting)
		pthread_cond_wait(&changed, &lock);
	if (t->usb) {
		free(t->usb->buffer);
		libusb_free_transfer(t->usb);
	}
	t->handle->refs--;
	memset(t, 0, sizeof *t);
	pthread_cond_broadcast(&changed);
}

/* With the lock held. */
static struct transfer *find_transfer(uint32_t id, uint64_t client)
{
	for (int i = 0; i < MAX_TRANSFERS; i++)
		if (transfers[i].state == READY && transfers[i].id == id && transfers[i].client == client)
			return &transfers[i];
	return NULL;
}

static int submit(struct handle *h, uint8_t endpoint, const uint8_t *data, int size, uint64_t client)
{
	struct transfer *t = NULL;
	uint8_t *copy = NULL;
	int ret = 0;

	pthread_mutex_lock(&lock);
	for (int i = 0; i < MAX_TRANSFERS && !t; i++)
		if (transfers[i].state == FREE)
			t = &transfers[i];
	if (!t) {
		pthread_mutex_unlock(&lock);
		return -WIN_ENOMEM;
	}
	*t = (struct transfer){.id = next_id++, .client = client, .handle = h};
	if (fake) {
		t->done = fake_write(data, size);
		t->ret = size;
		pthread_cond_broadcast(&changed);
	} else {
		copy = malloc(size ? size : 1);
		t->usb = libusb_alloc_transfer(0);
		if (!copy || !t->usb) {
			ret = LIBUSB_ERROR_NO_MEM;
		} else {
			memcpy(copy, data, size);
			/* No timeout here: the app decides in reap() how long it waits. */
			libusb_fill_bulk_transfer(t->usb, h->usb, endpoint, copy, size, transfer_done, t, 0);
			ret = libusb_submit_transfer(t->usb);
		}
	}
	if (ret) {
		say("write failed: %s", libusb_error_name(ret));
		free(copy);
		libusb_free_transfer(t->usb);
		memset(t, 0, sizeof *t);
		ret = win_error(ret);
	} else {
		h->refs++;
		t->state = READY;
		ret = t->id;
	}
	pthread_mutex_unlock(&lock);
	return ret;
}

static int reap(uint32_t id, unsigned timeout, int cancel, uint64_t client)
{
	struct timespec until = deadline(timeout);
	int ret, late = 0;

	pthread_mutex_lock(&lock);
	struct transfer *t = find_transfer(id, client);
	if (!t) {
		pthread_mutex_unlock(&lock);
		return -WIN_EINVAL;
	}
	t->waiting++;
	while (!t->done && !late)
		late = pthread_cond_timedwait(&changed, &lock, &until);
	if (!t->done && cancel) {
		say("write not finished in %u ms, cancelled", timeout);
		stop_transfer(t);
	}
	ret = t->done ? t->ret : -WIN_ETIMEDOUT;
	t->waiting--;
	pthread_cond_broadcast(&changed);
	pthread_mutex_unlock(&lock);
	return ret;
}

static void release_transfer(uint32_t id, uint64_t client)
{
	pthread_mutex_lock(&lock);
	struct transfer *t = find_transfer(id, client);
	if (t)
		free_transfer(t);
	pthread_mutex_unlock(&lock);
}

static int read_device(struct handle *h, uint8_t endpoint, uint8_t *data, int size, unsigned timeout)
{
	int got = 0;

	if (fake) {
		struct timespec until = deadline(timeout);
		int late = 0;
		pthread_mutex_lock(&lock);
		while (!(got = fake_read(data, size)) && !late)
			late = pthread_cond_timedwait(&changed, &lock, &until);
		pthread_mutex_unlock(&lock);
		return got ? got : -WIN_ETIMEDOUT;
	}
	int ret = libusb_bulk_transfer(h->usb, endpoint, data, size, &got, timeout);
	/* Data that came before a timeout counts: dropping it would lose part of an answer. */
	if (!ret || got)
		return got;
	if (ret != LIBUSB_ERROR_TIMEOUT && !(ret == LIBUSB_ERROR_NO_DEVICE && h->gone++))
		say("read failed: %s", libusb_error_name(ret));
	return win_error(ret);
}

/* ---- devices and handles ---- */

/* A config descriptor that holds nothing but this interface, as Windows shows it. */
static void describe(struct bridge_device *out, libusb_device *dev, const struct libusb_device_descriptor *d,
		     const struct libusb_config_descriptor *c, const struct libusb_interface_descriptor *i)
{
	int length = 9 + 9 + 7 * i->bNumEndpoints;

	memset(out, 0, sizeof *out);
	out->bus = libusb_get_bus_number(dev);
	out->address = libusb_get_device_address(dev);
	memcpy(out->device, d, 18);
	memcpy(out->config, (uint8_t[]){9, 2, length, 0, 1, c->bConfigurationValue, 0, c->bmAttributes, c->MaxPower}, 9);
	memcpy(out->interface_, (uint8_t[]){9, 4, i->bInterfaceNumber, 0, i->bNumEndpoints, i->bInterfaceClass,
					    i->bInterfaceSubClass, i->bInterfaceProtocol, 0}, 9);
	for (int k = 0; k < i->bNumEndpoints; k++) {
		const struct libusb_endpoint_descriptor *e = &i->endpoint[k];
		memcpy(out->endpoint[k], (uint8_t[]){7, 5, e->bEndpointAddress, e->bmAttributes,
						     e->wMaxPacketSize & 0xff, e->wMaxPacketSize >> 8, e->bInterval}, 7);
	}
}

static int list_devices(struct bridge_device *out)
{
	libusb_device **list;
	int n = 0;

	if (fake) {
		pthread_mutex_lock(&lock);
		n = fake_list(out);
		pthread_mutex_unlock(&lock);
		return n;
	}
	ssize_t count = libusb_get_device_list(usb, &list);
	for (ssize_t k = 0; k < count; k++) {
		struct libusb_device_descriptor d;
		struct libusb_config_descriptor *c;
		if (libusb_get_device_descriptor(list[k], &d) || d.idVendor != DJI_VENDOR_ID ||
		    libusb_get_active_config_descriptor(list[k], &c))
			continue;
		for (int j = 0; j < c->bNumInterfaces && n < BRIDGE_MAX_DEVICES; j++) {
			const struct libusb_interface_descriptor *i = c->interface[j].altsetting;
			if (c->interface[j].num_altsetting == 1 && i->bInterfaceClass == 0xff &&
			    i->bInterfaceSubClass == 0x43 && i->bNumEndpoints <= BRIDGE_MAX_ENDPOINTS)
				describe(&out[n++], list[k], &d, c, i);
		}
		libusb_free_config_descriptor(c);
	}
	if (count >= 0)
		libusb_free_device_list(list, 1);
	return n;
}

static int open_device(uint32_t bus_address, uint64_t client)
{
	libusb_device_handle *u = NULL;
	int ret = LIBUSB_ERROR_NO_DEVICE, id = -WIN_ENOMEM;

	if (fake) {
		ret = 0;
	} else {
		libusb_device **list;
		ssize_t count = libusb_get_device_list(usb, &list);
		for (ssize_t k = 0; k < count; k++) {
			struct libusb_device_descriptor d;
			uint32_t where = libusb_get_bus_number(list[k]) << 8 | libusb_get_device_address(list[k]);
			if (where == bus_address && !libusb_get_device_descriptor(list[k], &d) &&
			    d.idVendor == DJI_VENDOR_ID) {
				ret = libusb_open(list[k], &u);
				break;
			}
		}
		if (count >= 0)
			libusb_free_device_list(list, 1);
	}
	if (ret) {
		say("cannot open the device: %s%s", libusb_error_name(ret),
		    ret == LIBUSB_ERROR_ACCESS ? " (is the udev rule installed?)" : "");
		return win_error(ret);
	}
	pthread_mutex_lock(&lock);
	for (int i = 0; i < MAX_HANDLES && id < 0; i++)
		if (!handles[i].used) {
			id = next_id++;
			handles[i] = (struct handle){.used = 1, .id = id, .client = client, .usb = u, .interface = -1};
		}
	pthread_mutex_unlock(&lock);
	if (id < 0 && u)
		libusb_close(u);
	return id;
}

/* With the lock held. */
static void close_handle(struct handle *h)
{
	h->closing = 1; /* from here on get_handle() does not return it */
	for (int i = 0; i < MAX_TRANSFERS; i++)
		if (transfers[i].state == READY && transfers[i].handle == h)
			free_transfer(&transfers[i]);
	while (h->refs)
		pthread_cond_wait(&changed, &lock);
	if (h->usb) {
		if (h->interface >= 0)
			libusb_release_interface(h->usb, h->interface);
		libusb_close(h->usb);
	}
	if (h->interface >= 0)
		say("closed interface %d", h->interface);
	memset(h, 0, sizeof *h);
}

static int close_by_id(uint32_t id, uint64_t client)
{
	int ret = -WIN_EINVAL;
	pthread_mutex_lock(&lock);
	for (int i = 0; i < MAX_HANDLES; i++)
		if (handles[i].used && !handles[i].closing && handles[i].id == id && handles[i].client == client) {
			close_handle(&handles[i]);
			ret = 0;
			break;
		}
	pthread_mutex_unlock(&lock);
	return ret;
}

static struct handle *get_handle(uint32_t id, uint64_t client)
{
	struct handle *found = NULL;
	pthread_mutex_lock(&lock);
	for (int i = 0; i < MAX_HANDLES && !found; i++)
		if (handles[i].used && !handles[i].closing && handles[i].id == id && handles[i].client == client)
			found = &handles[i];
	if (found)
		found->refs++;
	pthread_mutex_unlock(&lock);
	return found;
}

static void put_handle(struct handle *h)
{
	pthread_mutex_lock(&lock);
	h->refs--;
	pthread_cond_broadcast(&changed);
	pthread_mutex_unlock(&lock);
}

static int claim(struct handle *h, int interface)
{
	int ret = fake ? 0 : libusb_claim_interface(h->usb, interface);
	if (ret) {
		say("cannot claim interface %d: %s%s", interface, libusb_error_name(ret),
		    ret == LIBUSB_ERROR_BUSY ? " (another program is using it)" : "");
		return win_error(ret);
	}
	h->interface = interface;
	say("opened interface %d", interface);
	return 0;
}

static int release(struct handle *h, int interface)
{
	int ret = fake ? 0 : libusb_release_interface(h->usb, interface);
	h->interface = -1;
	say("closed interface %d", interface);
	return win_error(ret);
}

/* ---- connections from the DLL ---- */

static int read_all(int s, void *data, size_t n)
{
	for (char *p = data; n;) {
		ssize_t k = read(s, p, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		p += k;
		n -= k;
	}
	return 0;
}

static int write_all(int s, const void *data, size_t n)
{
	for (const char *p = data; n;) {
		ssize_t k = send(s, p, n, MSG_NOSIGNAL);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		p += k;
		n -= k;
	}
	return 0;
}

static unsigned limit(uint32_t timeout)
{
	return timeout && timeout < MAX_TIMEOUT_MS ? timeout : MAX_TIMEOUT_MS;
}

/* Returns the answer's ret; *len is set if data in `out` belongs to it. */
static int handle_request(const struct bridge_request *q, uint64_t client, uint8_t *in, uint8_t *out, uint32_t *len)
{
	int ret = -WIN_EINVAL;

	switch (q->op) {
	case OP_LIST:
		ret = list_devices((struct bridge_device *)out);
		*len = ret * sizeof(struct bridge_device);
		return ret;
	case OP_OPEN:
		return open_device(q->a, client);
	case OP_CLOSE:
		return close_by_id(q->a, client);
	case OP_REAP:
		return reap(q->a, q->b, q->c, client);
	case OP_FREE:
		release_transfer(q->a, client);
		return 0;
	}

	struct handle *h = get_handle(q->a, client);
	if (!h)
		return -WIN_EIO;
	switch (q->op) {
	case OP_CLAIM:
		ret = claim(h, q->b);
		break;
	case OP_RELEASE:
		ret = release(h, q->b);
		break;
	case OP_READ:
		if (q->c <= BRIDGE_MAX_DATA)
			ret = read_device(h, q->b, out, q->c, limit(q->d));
		if (ret > 0)
			*len = ret;
		break;
	case OP_SUBMIT:
		ret = submit(h, q->b, in, q->len, client);
		break;
	case OP_WRITE: {
		int id = submit(h, q->b, in, q->len, client);
		ret = id;
		if (id >= 0) {
			ret = reap(id, limit(q->d), 1, client);
			release_transfer(id, client);
		}
		break;
	}
	}
	put_handle(h);
	return ret;
}

static int token_matches(const char *other)
{
	unsigned diff = 0;
	for (int i = 0; i < BRIDGE_TOKEN_LEN; i++)
		diff |= (unsigned char)(token[i] ^ other[i]);
	return !diff;
}

static int add_client(uint64_t id)
{
	int k = -1;
	pthread_mutex_lock(&lock);
	for (int i = 0; i < MAX_HANDLES; i++)
		if (clients[i].connections && clients[i].id == id)
			k = i;
	for (int i = 0; i < MAX_HANDLES && k < 0; i++)
		if (!clients[i].connections)
			k = i;
	if (k >= 0) {
		clients[k].id = id;
		clients[k].connections++;
	}
	pthread_mutex_unlock(&lock);
	return k;
}

static void remove_client(int k)
{
	pthread_mutex_lock(&lock);
	uint64_t id = clients[k].id; /* close_handle() can let go of the lock, and the slot be reused */
	if (!--clients[k].connections)
		for (int i = 0; i < MAX_HANDLES; i++)
			if (handles[i].used && !handles[i].closing && handles[i].client == id)
				close_handle(&handles[i]);
	pthread_mutex_unlock(&lock);
}

static void *serve(void *arg)
{
	int s = (int)(intptr_t)arg, one = 1, k;
	uint8_t *in = malloc(BRIDGE_MAX_DATA), *out = malloc(BRIDGE_MAX_DATA);
	struct bridge_hello hello;
	struct bridge_request q;

	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	if (in && out && !read_all(s, &hello, sizeof hello) && token_matches(hello.token) &&
	    (k = add_client(hello.client)) >= 0) {
		while (!read_all(s, &q, sizeof q) && q.len <= BRIDGE_MAX_DATA && !read_all(s, in, q.len)) {
			struct bridge_response r = {0, 0};
			r.ret = handle_request(&q, hello.client, in, out, &r.len);
			if (write_all(s, &r, sizeof r) || write_all(s, out, r.len))
				break;
		}
		remove_client(k);
	}
	free(in);
	free(out);
	close(s);
	return NULL;
}

static void start_thread(void *(*run)(void *), void *arg)
{
	pthread_t thread;
	if (!pthread_create(&thread, NULL, run, arg))
		pthread_detach(thread);
	else if (run == serve)
		close((int)(intptr_t)arg);
}

static void *accept_connections(void *arg)
{
	for (;;) {
		int s = accept4((int)(intptr_t)arg, NULL, NULL, SOCK_CLOEXEC);
		if (s >= 0)
			start_thread(serve, (void *)(intptr_t)s);
	}
	return NULL;
}

static void *handle_usb_events(void *arg)
{
	(void)arg;
	for (;;)
		libusb_handle_events(usb);
	return NULL;
}

/* ---- */

static int print_devices(void)
{
	struct bridge_device d[BRIDGE_MAX_DEVICES];
	int n = list_devices(d);
	for (int i = 0; i < n; i++)
		printf("bus %d device %d: %02x%02x:%02x%02x interface %d\n", d[i].bus, d[i].address, d[i].device[9],
		       d[i].device[8], d[i].device[11], d[i].device[10], d[i].interface_[2]);
	if (!n)
		puts("no DJI device found");
	return !n;
}

static int run_command(char **command)
{
	extern char **environ;
	struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t size = sizeof addr;
	uint8_t secret[BRIDGE_TOKEN_LEN / 2];
	char port[8];
	pid_t pid;
	int status, err;
	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);

	if (s < 0 || bind(s, (struct sockaddr *)&addr, size) || listen(s, 16) ||
	    getsockname(s, (struct sockaddr *)&addr, &size) ||
	    getrandom(secret, sizeof secret, 0) != sizeof secret) {
		perror("dji-usb-bridge");
		return 1;
	}
	for (size_t i = 0; i < sizeof secret; i++)
		snprintf(token + 2 * i, 3, "%02x", secret[i]);
	snprintf(port, sizeof port, "%d", ntohs(addr.sin_port));
	setenv(BRIDGE_ENV_PORT, port, 1);
	setenv(BRIDGE_ENV_TOKEN, token, 1);
	start_thread(accept_connections, (void *)(intptr_t)s);
	err = posix_spawnp(&pid, command[0], NULL, NULL, command, environ);
	if (err) {
		fprintf(stderr, "dji-usb-bridge: %s: %s\n", command[0], strerror(err));
		return 127;
	}
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			return 1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

int main(int argc, char **argv)
{
	pthread_condattr_t monotonic;

	if (argc > 1 && !strcmp(argv[1], "--fake")) {
		fake = 1;
		argv++;
		argc--;
	}
	if (argc < 2 || (argv[1][0] == '-' && strcmp(argv[1], "--list"))) {
		fprintf(stderr, "usage: dji-usb-bridge COMMAND...  run COMMAND with access to DJI devices\n"
				"       dji-usb-bridge --list      show the devices\n"
				"       dji-usb-bridge --fake ...  with an imitated device, for tests\n");
		return 2;
	}
	pthread_condattr_init(&monotonic);
	pthread_condattr_setclock(&monotonic, CLOCK_MONOTONIC);
	pthread_cond_init(&changed, &monotonic);
	if (!fake) {
		int ret = libusb_init(&usb);
		if (ret) {
			fprintf(stderr, "dji-usb-bridge: libusb: %s\n", libusb_error_name(ret));
			return 1;
		}
	}
	if (!strcmp(argv[1], "--list"))
		return print_devices();
	if (!fake)
		start_thread(handle_usb_events, NULL);
	return run_command(argv + 1);
}
