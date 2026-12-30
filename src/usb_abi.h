/* SPDX-License-Identifier: GPL-3.0-only */
/* Derived from bridge/usb0dji.h of https://github.com/zoladkow/dji-linux-assistant (GPLv3), changed December 2026. */
/*
 * Data structures that the app shares with its libusb0_dji.dll. They are those of libusb-win32
 * (usb.h of libusb 0.1, packed), except that a device has 1024 bytes for its path instead of 512.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#pragma pack(push, 1)
struct usb_endpoint {
	uint8_t desc[9];
	void *extra;
	int extralen;
};

struct usb_altsetting {
	uint8_t desc[9];
	struct usb_endpoint *endpoint;
	void *extra;
	int extralen;
};

struct usb_interface {
	struct usb_altsetting *altsetting;
	int num_altsetting;
};

struct usb_config {
	uint8_t desc[9];
	struct usb_interface *interface_;
	void *extra;
	int extralen;
};

struct usb_bus;

struct usb_device {
	struct usb_device *next, *prev;
	char filename[1024];
	struct usb_bus *bus;
	uint8_t desc[18];
	struct usb_config *config;
	void *dev;
	uint8_t devnum, num_children;
	struct usb_device **children;
};

struct usb_bus {
	struct usb_bus *next, *prev;
	char dirname[512];
	struct usb_device *devices;
	uint32_t location;
	struct usb_device *root_dev;
};
#pragma pack(pop)

/* The DLL is 32-bit. A wrong offset would crash the app or hide the device from it. */
_Static_assert(offsetof(struct usb_bus, devices) == 0x208, "usb_bus");
_Static_assert(offsetof(struct usb_device, desc) == 0x40c, "usb_device");
_Static_assert(offsetof(struct usb_device, config) == 0x41e, "usb_device");
_Static_assert(offsetof(struct usb_device, children) == 0x428, "usb_device");
_Static_assert(sizeof(struct usb_config) == 0x15, "usb_config");
_Static_assert(sizeof(struct usb_altsetting) == 0x15, "usb_altsetting");
_Static_assert(sizeof(struct usb_endpoint) == 0x11, "usb_endpoint");
