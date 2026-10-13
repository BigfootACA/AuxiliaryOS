/* SPDX-License-Identifier: BSD-3-Clause */

#ifndef KERNEL_VIRTIO_MEM_H
#define KERNEL_VIRTIO_MEM_H

#include<defines.h>
#include<stdint.h>

#define VIRTIO_ID_MEM 24U

#define VIRTIO_MEM_F_ACPI_PXM 0U
#define VIRTIO_MEM_F_UNPLUGGED_INACCESSIBLE 1U
#define VIRTIO_MEM_F_PERSISTENT_SUSPEND 2U

#define VIRTIO_MEM_REQ_PLUG 0U
#define VIRTIO_MEM_REQ_UNPLUG 1U
#define VIRTIO_MEM_REQ_UNPLUG_ALL 2U
#define VIRTIO_MEM_REQ_STATE 3U

#define VIRTIO_MEM_RESP_ACK 0U
#define VIRTIO_MEM_RESP_NACK 1U
#define VIRTIO_MEM_RESP_BUSY 2U
#define VIRTIO_MEM_RESP_ERROR 3U

#define VIRTIO_MEM_STATE_PLUGGED 0U
#define VIRTIO_MEM_STATE_UNPLUGGED 1U
#define VIRTIO_MEM_STATE_MIXED 2U

typedef struct virtio_mem_req_plug{
	uint64_t addr;
	uint16_t nb_blocks;
	uint16_t padding[3];
}cdecl_attr_packed virtio_mem_req_plug;

typedef struct virtio_mem_req{
	uint16_t type;
	uint16_t padding[3];
	union{
		virtio_mem_req_plug plug;
		virtio_mem_req_plug unplug;
		virtio_mem_req_plug state;
	}u;
}cdecl_attr_packed virtio_mem_req;

typedef struct virtio_mem_resp{
	uint16_t type;
	uint16_t padding[3];
	union{
		struct{
			uint16_t state;
		}state;
	}u;
}cdecl_attr_packed virtio_mem_resp;

typedef struct virtio_mem_config{
	uint64_t block_size;
	uint16_t node_id;
	uint8_t padding[6];
	uint64_t addr;
	uint64_t region_size;
	uint64_t usable_region_size;
	uint64_t plugged_size;
	uint64_t requested_size;
}cdecl_attr_packed virtio_mem_config;

static_assert(sizeof(virtio_mem_req)==24,"VirtIO memory request ABI mismatch");
static_assert(sizeof(virtio_mem_resp)==10,"VirtIO memory response ABI mismatch");
static_assert(sizeof(virtio_mem_config)==56,"VirtIO memory config ABI mismatch");

#endif
