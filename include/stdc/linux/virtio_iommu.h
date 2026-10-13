/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _LINUX_VIRTIO_IOMMU_H
#define _LINUX_VIRTIO_IOMMU_H

#include<stdint.h>
#include<defines.h>

#define VIRTIO_IOMMU_F_INPUT_RANGE	0U
#define VIRTIO_IOMMU_F_DOMAIN_RANGE	1U
#define VIRTIO_IOMMU_F_MAP_UNMAP	2U
#define VIRTIO_IOMMU_F_BYPASS		3U
#define VIRTIO_IOMMU_F_PROBE		4U
#define VIRTIO_IOMMU_F_MMIO		5U
#define VIRTIO_IOMMU_F_BYPASS_CONFIG	6U

typedef struct virtio_iommu_range_64{
	uint64_t start;
	uint64_t end;
}cdecl_attr_packed virtio_iommu_range_64;

typedef struct virtio_iommu_range_32{
	uint32_t start;
	uint32_t end;
}cdecl_attr_packed virtio_iommu_range_32;

typedef struct virtio_iommu_config{
	uint64_t page_size_mask;
	virtio_iommu_range_64 input_range;
	virtio_iommu_range_32 domain_range;
	uint32_t probe_size;
	uint8_t bypass;
	uint8_t reserved[3];
}cdecl_attr_packed virtio_iommu_config;

#define VIRTIO_IOMMU_T_ATTACH		0x01U
#define VIRTIO_IOMMU_T_DETACH		0x02U
#define VIRTIO_IOMMU_T_MAP		0x03U
#define VIRTIO_IOMMU_T_UNMAP		0x04U
#define VIRTIO_IOMMU_T_PROBE		0x05U

#define VIRTIO_IOMMU_S_OK		0x00U
#define VIRTIO_IOMMU_S_IOERR		0x01U
#define VIRTIO_IOMMU_S_UNSUPP		0x02U
#define VIRTIO_IOMMU_S_DEVERR		0x03U
#define VIRTIO_IOMMU_S_INVAL		0x04U
#define VIRTIO_IOMMU_S_RANGE		0x05U
#define VIRTIO_IOMMU_S_NOENT		0x06U
#define VIRTIO_IOMMU_S_FAULT		0x07U
#define VIRTIO_IOMMU_S_NOMEM		0x08U

typedef struct virtio_iommu_req_head{
	uint8_t type;
	uint8_t reserved[3];
}cdecl_attr_packed virtio_iommu_req_head;

typedef struct virtio_iommu_req_tail{
	uint8_t status;
	uint8_t reserved[3];
}cdecl_attr_packed virtio_iommu_req_tail;

#define VIRTIO_IOMMU_ATTACH_F_BYPASS	BIT(0)

typedef struct virtio_iommu_req_attach{
	virtio_iommu_req_head head;
	uint32_t domain;
	uint32_t endpoint;
	uint32_t flags;
	uint8_t reserved[4];
	virtio_iommu_req_tail tail;
}cdecl_attr_packed virtio_iommu_req_attach;

typedef struct virtio_iommu_req_detach{
	virtio_iommu_req_head head;
	uint32_t domain;
	uint32_t endpoint;
	uint8_t reserved[8];
	virtio_iommu_req_tail tail;
}cdecl_attr_packed virtio_iommu_req_detach;

#define VIRTIO_IOMMU_MAP_F_READ		BIT(0)
#define VIRTIO_IOMMU_MAP_F_WRITE	BIT(1)
#define VIRTIO_IOMMU_MAP_F_MMIO		BIT(2)

typedef struct virtio_iommu_req_map{
	virtio_iommu_req_head head;
	uint32_t domain;
	uint64_t virt_start;
	uint64_t virt_end;
	uint64_t phys_start;
	uint32_t flags;
	virtio_iommu_req_tail tail;
}cdecl_attr_packed virtio_iommu_req_map;

typedef struct virtio_iommu_req_unmap{
	virtio_iommu_req_head head;
	uint32_t domain;
	uint64_t virt_start;
	uint64_t virt_end;
	uint8_t reserved[4];
	virtio_iommu_req_tail tail;
}cdecl_attr_packed virtio_iommu_req_unmap;

static_assert(sizeof(virtio_iommu_config)==40,"VirtIO IOMMU config layout mismatch");
static_assert(sizeof(virtio_iommu_req_attach)==24,"VirtIO IOMMU attach layout mismatch");
static_assert(sizeof(virtio_iommu_req_detach)==24,"VirtIO IOMMU detach layout mismatch");
static_assert(sizeof(virtio_iommu_req_map)==40,"VirtIO IOMMU map layout mismatch");
static_assert(sizeof(virtio_iommu_req_unmap)==32,"VirtIO IOMMU unmap layout mismatch");

#endif
