/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_INTERACTION_INPUT_VIRTIO_INPUT_PROTOCOL_H
#define _KERNEL_DRIVERS_INTERACTION_INPUT_VIRTIO_INPUT_PROTOCOL_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>

#define VIRTIO_ID_INPUT 18U

#define VIRTIO_INPUT_CFG_UNSET     0x00U
#define VIRTIO_INPUT_CFG_ID_NAME   0x01U
#define VIRTIO_INPUT_CFG_ID_SERIAL 0x02U
#define VIRTIO_INPUT_CFG_ID_DEVIDS 0x03U
#define VIRTIO_INPUT_CFG_PROP_BITS 0x10U
#define VIRTIO_INPUT_CFG_EV_BITS   0x11U
#define VIRTIO_INPUT_CFG_ABS_INFO  0x12U

typedef struct virtio_input_absinfo virtio_input_absinfo;
typedef struct virtio_input_devids virtio_input_devids;
typedef struct virtio_input_config virtio_input_config;
typedef struct virtio_input_event virtio_input_event;

struct virtio_input_absinfo{
	uint32_t min;
	uint32_t max;
	uint32_t fuzz;
	uint32_t flat;
	uint32_t res;
}cdecl_attr_packed;

struct virtio_input_devids{
	uint16_t bustype;
	uint16_t vendor;
	uint16_t product;
	uint16_t version;
}cdecl_attr_packed;

struct virtio_input_config{
	uint8_t select;
	uint8_t subsel;
	uint8_t size;
	uint8_t reserved[5];
	union{
		char string[128];
		uint8_t bitmap[128];
		virtio_input_absinfo abs;
		virtio_input_devids ids;
	}u;
}cdecl_attr_packed;

struct virtio_input_event{
	uint16_t type;
	uint16_t code;
	uint32_t value;
}cdecl_attr_packed;

static_assert(offsetof(virtio_input_config,u)==8,"VirtIO input config layout mismatch");
static_assert(sizeof(virtio_input_absinfo)==20,"VirtIO input ABS layout mismatch");
static_assert(sizeof(virtio_input_devids)==8,"VirtIO input ID layout mismatch");
static_assert(sizeof(virtio_input_event)==8,"VirtIO input event layout mismatch");

#endif
