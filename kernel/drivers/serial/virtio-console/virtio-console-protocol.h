/*
 * Copyright (C) Red Hat, Inc. 2009-2011
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * VirtIO console protocol definitions.
 */

#ifndef _KERNEL_DRIVERS_SERIAL_VIRTIO_CONSOLE_PROTOCOL_H
#define _KERNEL_DRIVERS_SERIAL_VIRTIO_CONSOLE_PROTOCOL_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>

#define VIRTIO_ID_CONSOLE 3U

#define VIRTIO_CONSOLE_F_SIZE       0U
#define VIRTIO_CONSOLE_F_MULTIPORT  1U
#define VIRTIO_CONSOLE_F_EMERG_WRITE 2U

#define VIRTIO_CONSOLE_BAD_ID UINT32_MAX

#define VIRTIO_CONSOLE_DEVICE_READY 0U
#define VIRTIO_CONSOLE_PORT_ADD     1U
#define VIRTIO_CONSOLE_PORT_REMOVE  2U
#define VIRTIO_CONSOLE_PORT_READY   3U
#define VIRTIO_CONSOLE_CONSOLE_PORT 4U
#define VIRTIO_CONSOLE_RESIZE       5U
#define VIRTIO_CONSOLE_PORT_OPEN    6U
#define VIRTIO_CONSOLE_PORT_NAME    7U

typedef struct virtio_console_config{
	uint16_t columns;
	uint16_t rows;
	uint32_t max_ports;
	uint32_t emergency_write;
}cdecl_attr_packed virtio_console_config;

typedef struct virtio_console_control{
	uint32_t id;
	uint16_t event;
	uint16_t value;
}cdecl_attr_packed virtio_console_control;

static_assert(sizeof(virtio_console_config)==12,"VirtIO console configuration size mismatch");
static_assert(sizeof(virtio_console_control)==8,"VirtIO console control size mismatch");

#endif
