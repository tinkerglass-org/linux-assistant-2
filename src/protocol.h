/* SPDX-License-Identifier: GPL-3.0-only */
/* Derived from bridge/proto.h of https://github.com/zoladkow/dji-linux-assistant (GPLv3), changed December 2026. */
/*
 * What libusb0_dji.dll (in Wine) and dji-usb-bridge (on Linux) say to each other over 127.0.0.1.
 * Little endian. The bridge hands port and token to the program it starts, in the environment.
 */
#pragma once
#include <stdint.h>

#define BRIDGE_ENV_PORT "DJI_USB_BRIDGE_PORT"
#define BRIDGE_ENV_TOKEN "DJI_USB_BRIDGE_TOKEN"
#define BRIDGE_TOKEN_LEN 32
#define BRIDGE_MAX_DATA (1u << 20)
#define BRIDGE_MAX_DEVICES 32
#define BRIDGE_MAX_ENDPOINTS 4

enum bridge_op {
	OP_LIST = 1, /* answer: an array of bridge_device, ret = their number */
	OP_OPEN,     /* a: bus << 8 | address; ret = handle */
	OP_CLOSE,    /* a: handle */
	OP_CLAIM,    /* a: handle, b: interface */
	OP_RELEASE,  /* a: handle, b: interface */
	OP_READ,     /* a: handle, b: endpoint, c: size, d: timeout in ms */
	OP_WRITE,    /* a: handle, b: endpoint, d: timeout in ms; data */
	OP_SUBMIT,   /* a: handle, b: endpoint; data; ret = transfer */
	OP_REAP,     /* a: transfer, b: timeout in ms, c: cancel on timeout */
	OP_FREE,     /* a: transfer */
};

/* First bytes of every connection. The handles of a client are closed with its last connection. */
struct bridge_hello {
	char token[BRIDGE_TOKEN_LEN];
	uint64_t client;
};

struct bridge_request {
	uint32_t op, a, b, c, d;
	uint32_t len; /* of the data that follows */
};

struct bridge_response {
	int32_t ret; /* negative: one of the error numbers below */
	uint32_t len;
};

/*
 * One entry per vendor interface: Windows makes each of them a device of its own, and the app picks
 * the device whose first interface has the number it wants.
 */
struct bridge_device {
	uint8_t bus, address;
	uint8_t device[18], config[9], interface_[9], endpoint[BRIDGE_MAX_ENDPOINTS][7];
};

/* Error numbers of libusb-win32, which differ from Linux's */
#define WIN_EIO 5
#define WIN_ENOMEM 12
#define WIN_EBUSY 16
#define WIN_EINVAL 22
#define WIN_ETIMEDOUT 116
