/* SPDX-License-Identifier: GPL-2.0-or-later */
/* MFI frames used by the QEMU MegaRAID 1078 and Gen2 adapters. */

#ifndef _KERNEL_MEGARAID_PROTOCOL_H
#define _KERNEL_MEGARAID_PROTOCOL_H

#include<defines.h>
#include<stdint.h>
#include<kernel/storage/scsi.h>

#define MEGARAID_VENDOR_LSI 0x1000U
#define MEGARAID_DEVICE_1078 0x0060U
#define MEGARAID_DEVICE_GEN2 0x0078U
#define MEGARAID_DEVICE_GEN2_0079 0x0079U

#define MEGARAID_MMIO_SIZE 0x100U
#define MEGARAID_FRAME_SIZE 64U
#define MEGARAID_FRAME_STORAGE 2048U
#define MEGARAID_MAX_LOGICAL_DRIVES 64U
#define MEGARAID_MAX_COMMANDS 63U
#define MEGARAID_COMMAND_TIMEOUT_MS 5000U
#define MEGARAID_SENSE_SIZE SCSI_SENSE_SIZE
#define MEGARAID_LD_LIST_SIZE \
	(sizeof(uint32_t)*2U+MEGARAID_MAX_LOGICAL_DRIVES*16U)

#define MEGARAID_REG_INBOUND_DOORBELL 0x20U
#define MEGARAID_REG_OUTBOUND_INTR_MASK 0x34U
#define MEGARAID_REG_INBOUND_QUEUE 0x40U
#define MEGARAID_REG_FW_STATUS 0xb0U
#define MEGARAID_REG_DIAGNOSTIC 0xf8U
#define MEGARAID_REG_SEQUENCE 0xfcU
#define MEGARAID_DIAG_WRITE_ENABLE 0x00000080U
#define MEGARAID_DIAG_RESET_ADAPTER 0x00000004U

#define MEGARAID_STATE_MASK 0xf0000000U
#define MEGARAID_STATE_UNDEFINED 0x00000000U
#define MEGARAID_STATE_BB_INIT 0x10000000U
#define MEGARAID_STATE_FW_INIT 0x40000000U
#define MEGARAID_STATE_WAIT_HANDSHAKE 0x60000000U
#define MEGARAID_STATE_FW_INIT_2 0x70000000U
#define MEGARAID_STATE_DEVICE_SCAN 0x80000000U
#define MEGARAID_STATE_BOOT_MESSAGE 0x90000000U
#define MEGARAID_STATE_FLUSH_CACHE 0xa0000000U
#define MEGARAID_STATE_READY 0xb0000000U
#define MEGARAID_STATE_OPERATIONAL 0xc0000000U
#define MEGARAID_STATE_FAULT 0xf0000000U

#define MEGARAID_INIT_READY 0x00000002U
#define MEGARAID_INIT_MFI_MODE 0x00000004U
#define MEGARAID_INIT_CLEAR_HANDSHAKE 0x00000008U
#define MEGARAID_INIT_HOTPLUG 0x00000010U
#define MEGARAID_INIT_ABORT 0x00000001U
#define MEGARAID_INIT_ADP_RESET 0x00000040U
#define MEGARAID_RESET_FLAGS \
	(MEGARAID_INIT_READY|MEGARAID_INIT_MFI_MODE|MEGARAID_INIT_ABORT)

#define MEGARAID_MFI_CMD_INIT 0x00U
#define MEGARAID_MFI_CMD_LD_READ 0x01U
#define MEGARAID_MFI_CMD_LD_WRITE 0x02U
#define MEGARAID_MFI_CMD_LD_SCSI_IO 0x03U
#define MEGARAID_MFI_CMD_DCMD 0x05U
#define MEGARAID_MFI_CMD_STATUS_INVALID 0xffU

#define MEGARAID_DCMD_LD_GET_LIST 0x03010000U

#define MEGARAID_FRAME_DONT_POST 0x0001U
#define MEGARAID_FRAME_SGL64 0x0002U
#define MEGARAID_FRAME_DIR_WRITE 0x0008U
#define MEGARAID_FRAME_DIR_READ 0x0010U

#define MEGARAID_SCSI_STATUS_GOOD 0x00U
#define MEGARAID_SCSI_STATUS_CHECK 0x02U

typedef struct megaraid_sge32{
	uint32_t address;
	uint32_t length;
}__attribute__((packed))megaraid_sge32;

typedef struct megaraid_sge64{
	uint64_t address;
	uint32_t length;
}__attribute__((packed))megaraid_sge64;

typedef struct megaraid_header{
	uint8_t command;
	uint8_t sense_length;
	uint8_t command_status;
	uint8_t scsi_status;
	uint8_t target;
	uint8_t lun;
	uint8_t cdb_length;
	uint8_t sge_count;
	uint32_t context;
	uint32_t pad;
	uint16_t flags;
	uint16_t timeout;
	uint32_t data_length;
}__attribute__((packed))megaraid_header;

typedef struct megaraid_init_frame{
	uint8_t command;
	uint8_t reserved0;
	uint8_t command_status;
	uint8_t reserved1;
	uint32_t driver_operations;
	uint32_t context;
	uint32_t pad;
	uint16_t flags;
	uint16_t reply_queue_mask;
	uint32_t data_length;
	uint32_t queue_info_low;
	uint32_t queue_info_high;
	uint32_t old_queue_info_low;
	uint32_t old_queue_info_high;
	uint32_t reserved2[2];
	uint32_t system_info_low;
	uint32_t system_info_high;
	uint32_t reserved3[2];
}__attribute__((packed))megaraid_init_frame;

typedef struct megaraid_init_queue_info{
	uint32_t flags;
	uint32_t reply_entries;
	uint32_t reply_queue_low;
	uint32_t reply_queue_high;
	uint32_t producer_low;
	uint32_t producer_high;
	uint32_t consumer_low;
	uint32_t consumer_high;
}__attribute__((packed))megaraid_init_queue_info;

typedef struct megaraid_pthru_frame{
	megaraid_header header;
	uint32_t sense_address_low;
	uint32_t sense_address_high;
	uint8_t cdb[SCSI_MAX_CDB_SIZE];
	uint8_t sgl[16];
}__attribute__((packed))megaraid_pthru_frame;

typedef struct megaraid_io_frame{
	megaraid_header header;
	uint32_t sense_address_low;
	uint32_t sense_address_high;
	uint64_t start_lba;
	uint8_t sgl[16];
}__attribute__((packed))megaraid_io_frame;

typedef struct megaraid_dcmd_frame{
	uint8_t command;
	uint8_t reserved0;
	uint8_t command_status;
	uint8_t reserved1[4];
	uint8_t sge_count;
	uint32_t context;
	uint32_t pad;
	uint16_t flags;
	uint16_t timeout;
	uint32_t data_length;
	uint32_t opcode;
	uint8_t mailbox[12];
	uint8_t sgl[16];
}__attribute__((packed))megaraid_dcmd_frame;

typedef struct megaraid_ld_entry{
	uint32_t reference;
	uint8_t state;
	uint8_t reserved[3];
	uint64_t size;
}__attribute__((packed))megaraid_ld_entry;

typedef struct megaraid_ld_list{
	uint32_t count;
	uint32_t reserved;
	megaraid_ld_entry entries[MEGARAID_MAX_LOGICAL_DRIVES];
}__attribute__((packed))megaraid_ld_list;

static_assert(sizeof(megaraid_header)==24,"MegaRAID header size mismatch");
static_assert(sizeof(megaraid_init_frame)==64,"MegaRAID init frame size mismatch");
static_assert(sizeof(megaraid_init_queue_info)==32,"MegaRAID queue info size mismatch");
static_assert(sizeof(megaraid_pthru_frame)==64,"MegaRAID pass-through frame size mismatch");
static_assert(sizeof(megaraid_io_frame)==56,"MegaRAID I/O frame size mismatch");
static_assert(sizeof(megaraid_dcmd_frame)==56,"MegaRAID DCMD frame size mismatch");
static_assert(sizeof(megaraid_ld_entry)==16,"MegaRAID logical-drive entry size mismatch");
static_assert(sizeof(megaraid_ld_list)==MEGARAID_LD_LIST_SIZE,"MegaRAID logical-drive list size mismatch");
static_assert(MEGARAID_FRAME_STORAGE>=128U*16U,"MegaRAID frame mapping is too small");

#endif
