/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VMware PVSCSI ring protocol, kept independent from the Linux SCSI API. */

#ifndef _KERNEL_PVSCSI_PROTOCOL_H
#define _KERNEL_PVSCSI_PROTOCOL_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<platform.h>

#define PVSCSI_PCI_VENDOR 0x15adU
#define PVSCSI_PCI_DEVICE 0x07c0U

#define PVSCSI_REG_COMMAND        0x0000U
#define PVSCSI_REG_COMMAND_DATA   0x0004U
#define PVSCSI_REG_COMMAND_STATUS 0x0008U
#define PVSCSI_REG_INTR_STATUS    0x100cU
#define PVSCSI_REG_INTR_MASK      0x2010U
#define PVSCSI_REG_KICK_NON_RW    0x3014U
#define PVSCSI_REG_KICK_RW        0x4018U
#define PVSCSI_MMIO_SIZE          0x8000U

#define PVSCSI_CMD_ADAPTER_RESET  1U
#define PVSCSI_CMD_ISSUE_SCSI     2U
#define PVSCSI_CMD_SETUP_RINGS    3U
#define PVSCSI_CMD_RESET_BUS      4U

#define PVSCSI_INTR_CMPL_0        BIT(0)
#define PVSCSI_INTR_CMPL_1        BIT(1)
#define PVSCSI_INTR_CMPL_MASK     (PVSCSI_INTR_CMPL_0|PVSCSI_INTR_CMPL_1)

#define PVSCSI_HOST_SUCCESS       0x00U
#define PVSCSI_HOST_LINKED        0x0aU
#define PVSCSI_HOST_LINKED_FLAG   0x0bU
#define PVSCSI_HOST_UNDERRUN      0x0cU
#define PVSCSI_HOST_NO_TARGET     0x11U
#define PVSCSI_HOST_DATA_RUN      0x12U
#define PVSCSI_SCSI_GOOD          0x00U
#define PVSCSI_SCSI_CHECK         0x02U
#define PVSCSI_SCSI_BUSY          0x08U
#define PVSCSI_SCSI_RESERVATION   0x18U

#define PVSCSI_FLAG_SG            BIT(0)
#define PVSCSI_FLAG_DIR_NONE     BIT(2)
#define PVSCSI_FLAG_DIR_TO_HOST  BIT(3)
#define PVSCSI_FLAG_DIR_TO_DEV   BIT(4)
#define PVSCSI_SIMPLE_QUEUE_TAG  0x20U

#define PVSCSI_RING_PAGES         1U
#define PVSCSI_REQUEST_ENTRIES    (PAGE_SIZE/sizeof(pvscsi_request))
#define PVSCSI_COMPLETION_ENTRIES (PAGE_SIZE/sizeof(pvscsi_completion))

typedef struct pvscsi_setup_rings{
	uint32_t request_pages;
	uint32_t completion_pages;
	uint64_t rings_state_pfn;
	uint64_t request_pfn[32];
	uint64_t completion_pfn[32];
}cdecl_attr_packed pvscsi_setup_rings;

typedef struct pvscsi_rings_state{
	uint32_t request_producer;
	uint32_t request_consumer;
	uint32_t request_log2;
	uint32_t completion_producer;
	uint32_t completion_consumer;
	uint32_t completion_log2;
	uint32_t request_threshold;
	uint8_t reserved[100];
	uint32_t message_producer;
	uint32_t message_consumer;
	uint32_t message_log2;
}cdecl_attr_packed pvscsi_rings_state;

typedef struct pvscsi_request{
	uint64_t context;
	uint64_t data_address;
	uint64_t data_length;
	uint64_t sense_address;
	uint32_t sense_length;
	uint32_t flags;
	uint8_t cdb[16];
	uint8_t cdb_length;
	uint8_t lun[8];
	uint8_t tag;
	uint8_t bus;
	uint8_t target;
	uint16_t vcpu_hint;
	uint8_t reserved[58];
}cdecl_attr_packed pvscsi_request;

typedef struct pvscsi_completion{
	uint64_t context;
	uint64_t data_length;
	uint32_t sense_length;
	uint16_t host_status;
	uint16_t scsi_status;
	uint32_t reserved[2];
}cdecl_attr_packed pvscsi_completion;

static_assert(sizeof(pvscsi_setup_rings)==528,"PVSCSI setup descriptor size mismatch");
static_assert(sizeof(pvscsi_rings_state)==140,"PVSCSI ring state size mismatch");
static_assert(sizeof(pvscsi_request)==128,"PVSCSI request descriptor size mismatch");
static_assert(sizeof(pvscsi_completion)==32,"PVSCSI completion descriptor size mismatch");
static_assert(PAGE_SIZE==4096U,"PVSCSI ring layout requires 4 KiB pages");

static inline uint16_t pvscsi_cpu_to_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static inline uint32_t pvscsi_cpu_to_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static inline uint64_t pvscsi_cpu_to_le64(uint64_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

static inline uint16_t pvscsi_le16_to_cpu(uint16_t value){
	return pvscsi_cpu_to_le16(value);
}

static inline uint32_t pvscsi_le32_to_cpu(uint32_t value){
	return pvscsi_cpu_to_le32(value);
}

static inline uint64_t pvscsi_le64_to_cpu(uint64_t value){
	return pvscsi_cpu_to_le64(value);
}

#endif
