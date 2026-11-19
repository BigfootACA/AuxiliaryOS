/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef FASTBOOT_BRIDGE_H
#define FASTBOOT_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <ipcbus.h>

#define FASTBOOT_BRIDGE_PATH "/kernel/usb/gadget/fastboot"
#define FASTBOOT_BRIDGE_MAX_DATA 65536U

typedef struct fastboot_bridge_event {
	uint64_t id;
	const char *kind;
	const char *text;
	const void *data;
	size_t data_size;
	uint64_t size;
} fastboot_bridge_event;

typedef int (*fastboot_bridge_event_fn)(void *,
		const fastboot_bridge_event *);

typedef struct fastboot_bridge_client {
	int bus;
	int events;
	fastboot_bridge_event_fn event;
	void *private;
	bool claimed;
	int error;
} fastboot_bridge_client;

int fastboot_bridge_open(fastboot_bridge_client *, int,
		fastboot_bridge_event_fn, void *);
int fastboot_bridge_reply(fastboot_bridge_client *, uint64_t, int,
		const char *, const char *);
int fastboot_bridge_poll(fastboot_bridge_client *, int);
int fastboot_bridge_close(fastboot_bridge_client *);
int fastboot_bridge_authorize(fastboot_bridge_client *,
		const char *const *, const char *const *, size_t);

#endif
