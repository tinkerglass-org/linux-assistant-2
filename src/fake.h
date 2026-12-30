/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * An imitated device for tests: five interfaces that send back what they get. Written data that starts
 * with STALL is never taken, UNPLUG removes the device for two seconds, MOVE changes its address.
 * Call everything with the bridge's lock held.
 */
#pragma once
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "protocol.h"

static uint8_t fake_data[8 << 20];
static size_t fake_size;
static uint8_t fake_address = 1;
static time_t fake_back; /* unplugged until then */

static time_t fake_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

static int fake_is(const uint8_t *data, int size, const char *word)
{
	return size == (int)strlen(word) && !memcmp(data, word, size);
}

/* Returns whether the write is finished. */
static int fake_write(const uint8_t *data, int size)
{
	if (fake_is(data, size, "STALL"))
		return 0;
	if (fake_is(data, size, "UNPLUG") || fake_is(data, size, "MOVE")) {
		fake_address++;
		fake_back = data[0] == 'U' ? fake_now() + 2 : 0;
	} else if (fake_size + size <= sizeof fake_data) {
		memcpy(fake_data + fake_size, data, size);
		fake_size += size;
	}
	return 1;
}

static int fake_read(uint8_t *data, int size)
{
	int n = fake_size < (size_t)size ? (int)fake_size : size;
	memcpy(data, fake_data, n);
	memmove(fake_data, fake_data + n, fake_size - n);
	fake_size -= n;
	return n;
}

static int fake_list(struct bridge_device *out)
{
	if (fake_now() < fake_back)
		return 0;
	for (int i = 0; i < 5; i++)
		out[i] = (struct bridge_device){
			.bus = 1,
			.address = fake_address,
			.device = {18, 1, 0, 2, 0, 0, 0, 64, 0xa3, 0x2c, 0x20, 0, 0, 1, 0, 0, 0, 1},
			.config = {9, 2, 32, 0, 1, 1, 0, 0x80, 250},
			.interface_ = {9, 4, 3 + i, 0, 2, 0xff, 0x43, 1, 0},
			.endpoint = {{7, 5, 3 + i, 2, 0, 2, 0}, {7, 5, 0x84 + i, 2, 0, 2, 0}},
		};
	return 5;
}
