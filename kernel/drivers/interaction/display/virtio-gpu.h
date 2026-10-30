/*
 * Copyright Red Hat, Inc. 2013-2014
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * VirtIO GPU 1.x 2D protocol definitions.
 */

#ifndef _KERNEL_VIRTIO_GPU_H
#define _KERNEL_VIRTIO_GPU_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>

#define VIRTIO_ID_GPU 16
#define VIRTIO_GPU_F_EDID 1
#define VIRTIO_GPU_EDID_MAX_SIZE 1024U
#define VIRTIO_GPU_EVENT_DISPLAY BIT(0)

#define VIRTIO_GPU_MAX_SCANOUTS 16

enum virtio_gpu_ctrl_type{
	VIRTIO_GPU_UNDEFINED=0,
	VIRTIO_GPU_CMD_GET_DISPLAY_INFO=0x0100,
	VIRTIO_GPU_CMD_RESOURCE_CREATE_2D,
	VIRTIO_GPU_CMD_RESOURCE_UNREF,
	VIRTIO_GPU_CMD_SET_SCANOUT,
	VIRTIO_GPU_CMD_RESOURCE_FLUSH,
	VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D,
	VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING,
	VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING,
	VIRTIO_GPU_CMD_GET_CAPSET_INFO,
	VIRTIO_GPU_CMD_GET_CAPSET,
	VIRTIO_GPU_CMD_GET_EDID,
	VIRTIO_GPU_RESP_OK_NODATA=0x1100,
	VIRTIO_GPU_RESP_OK_DISPLAY_INFO,
	VIRTIO_GPU_RESP_OK_CAPSET_INFO,
	VIRTIO_GPU_RESP_OK_CAPSET,
	VIRTIO_GPU_RESP_OK_EDID,
	VIRTIO_GPU_RESP_ERR_UNSPEC=0x1200,
	VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY,
	VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID,
	VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID,
	VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID,
	VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER,
};

enum virtio_gpu_formats{
	VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM=1,
	VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM=2,
	VIRTIO_GPU_FORMAT_A8R8G8B8_UNORM=3,
	VIRTIO_GPU_FORMAT_X8R8G8B8_UNORM=4,
	VIRTIO_GPU_FORMAT_R8G8B8A8_UNORM=67,
	VIRTIO_GPU_FORMAT_X8B8G8R8_UNORM=68,
	VIRTIO_GPU_FORMAT_A8B8G8R8_UNORM=121,
	VIRTIO_GPU_FORMAT_R8G8B8X8_UNORM=134,
};

typedef struct virtio_gpu_ctrl_hdr{
	uint32_t type;
	uint32_t flags;
	uint64_t fence_id;
	uint32_t ctx_id;
	uint8_t ring_idx;
	uint8_t padding[3];
}virtio_gpu_ctrl_hdr;

typedef struct virtio_gpu_rect{
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
}virtio_gpu_rect;

typedef struct virtio_gpu_resource_unref{
	virtio_gpu_ctrl_hdr hdr;
	uint32_t resource_id;
	uint32_t padding;
}virtio_gpu_resource_unref;

typedef struct virtio_gpu_resource_create_2d{
	virtio_gpu_ctrl_hdr hdr;
	uint32_t resource_id;
	uint32_t format;
	uint32_t width;
	uint32_t height;
}virtio_gpu_resource_create_2d;

typedef struct virtio_gpu_set_scanout{
	virtio_gpu_ctrl_hdr hdr;
	virtio_gpu_rect r;
	uint32_t scanout_id;
	uint32_t resource_id;
}virtio_gpu_set_scanout;

typedef struct virtio_gpu_resource_flush{
	virtio_gpu_ctrl_hdr hdr;
	virtio_gpu_rect r;
	uint32_t resource_id;
	uint32_t padding;
}virtio_gpu_resource_flush;

typedef struct virtio_gpu_transfer_to_host_2d{
	virtio_gpu_ctrl_hdr hdr;
	virtio_gpu_rect r;
	uint64_t offset;
	uint32_t resource_id;
	uint32_t padding;
}virtio_gpu_transfer_to_host_2d;

typedef struct virtio_gpu_mem_entry{
	uint64_t addr;
	uint32_t length;
	uint32_t padding;
}virtio_gpu_mem_entry;

typedef struct virtio_gpu_resource_attach_backing{
	virtio_gpu_ctrl_hdr hdr;
	uint32_t resource_id;
	uint32_t nr_entries;
}virtio_gpu_resource_attach_backing;

typedef struct virtio_gpu_display_one{
	virtio_gpu_rect r;
	uint32_t enabled;
	uint32_t flags;
}virtio_gpu_display_one;

typedef struct virtio_gpu_resp_display_info{
	virtio_gpu_ctrl_hdr hdr;
	virtio_gpu_display_one pmodes[VIRTIO_GPU_MAX_SCANOUTS];
}virtio_gpu_resp_display_info;

typedef struct virtio_gpu_config{
	uint32_t events_read;
	uint32_t events_clear;
	uint32_t num_scanouts;
	uint32_t num_capsets;
}virtio_gpu_config;

typedef struct virtio_gpu_cmd_get_edid{
	virtio_gpu_ctrl_hdr hdr;
	uint32_t scanout;
	uint32_t padding;
}virtio_gpu_cmd_get_edid;

typedef struct virtio_gpu_resp_edid{
	virtio_gpu_ctrl_hdr hdr;
	uint32_t size;
	uint32_t padding;
	uint8_t edid[VIRTIO_GPU_EDID_MAX_SIZE];
}virtio_gpu_resp_edid;

static_assert(sizeof(virtio_gpu_ctrl_hdr)==24,"VirtIO GPU header ABI mismatch");
static_assert(offsetof(virtio_gpu_ctrl_hdr,ctx_id)==16,"VirtIO GPU header offset mismatch");
static_assert(sizeof(virtio_gpu_rect)==16,"VirtIO GPU rectangle ABI mismatch");
static_assert(sizeof(virtio_gpu_mem_entry)==16,"VirtIO GPU memory entry ABI mismatch");
static_assert(sizeof(virtio_gpu_resp_display_info)==408,"VirtIO GPU display response ABI mismatch");
static_assert(VIRTIO_GPU_CMD_GET_EDID==0x010a&&VIRTIO_GPU_RESP_OK_EDID==0x1104,"VirtIO GPU EDID opcode ABI");
static_assert(sizeof(virtio_gpu_cmd_get_edid)==32,"VirtIO GPU EDID command ABI");
static_assert(sizeof(virtio_gpu_resp_edid)==1056&&offsetof(virtio_gpu_resp_edid,edid)==32,"VirtIO GPU EDID response ABI");

#endif
