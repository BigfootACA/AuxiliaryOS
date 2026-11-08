/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Minimal MPI-1 protocol used by the QEMU LSI SAS1068 controller. */

#ifndef _KERNEL_MPTSAS_PROTOCOL_H
#define _KERNEL_MPTSAS_PROTOCOL_H

#include<defines.h>
#include<stdint.h>
#include<kernel/storage/scsi.h>

#define MPTSAS_VENDOR_LSI 0x1000U
#define MPTSAS_DEVICE_1068 0x0054U
#define MPTSAS_DEVICE_1068E 0x0058U

#define MPTSAS_BAR_MMIO 1U
#define MPTSAS_MMIO_SIZE 0x4000U
#define MPTSAS_REQUEST_SIZE 128U
#define MPTSAS_REPLY_SIZE 128U
#define MPTSAS_REPLY_COUNT 128U
#define MPTSAS_SENSE_SIZE SCSI_SENSE_SIZE
#define MPTSAS_MAX_TARGETS 8U
#define MPTSAS_COMMAND_TIMEOUT_MS 5000U

#define MPTSAS_DOORBELL 0x00U
#define MPTSAS_WRITE_SEQUENCE 0x04U
#define MPTSAS_DIAGNOSTIC 0x08U
#define MPTSAS_HOST_INTERRUPT_STATUS 0x30U
#define MPTSAS_HOST_INTERRUPT_MASK 0x34U
#define MPTSAS_REQUEST_POST_FIFO 0x40U
#define MPTSAS_REPLY_FIFO 0x44U

#define MPTSAS_IOC_STATE_MASK 0xf0000000U
#define MPTSAS_IOC_STATE_READY 0x10000000U
#define MPTSAS_IOC_STATE_OPERATIONAL 0x20000000U
#define MPTSAS_IOC_STATE_FAULT 0x40000000U
#define MPTSAS_FUNCTION_SCSI_IO 0x00U
#define MPTSAS_FUNCTION_IOC_INIT 0x02U
#define MPTSAS_FUNCTION_IOC_FACTS 0x03U
#define MPTSAS_FUNCTION_PORT_FACTS 0x05U
#define MPTSAS_FUNCTION_PORT_ENABLE 0x06U
#define MPTSAS_FUNCTION_HANDSHAKE 0x42U
#define MPTSAS_FUNCTION_MESSAGE_UNIT_RESET 0x40U

#define MPTSAS_DOORBELL_ACTIVE 0x08000000U
#define MPTSAS_DOORBELL_FUNCTION_SHIFT 24U
#define MPTSAS_DOORBELL_LENGTH_SHIFT 16U
#define MPTSAS_DOORBELL_DATA_MASK 0x0000ffffU
#define MPTSAS_HOST_INTERRUPT_REPLY 0x00000008U
#define MPTSAS_HOST_INTERRUPT_DOORBELL 0x00000001U
#define MPTSAS_HOST_INTERRUPT_MASK_ALL \
	(MPTSAS_HOST_INTERRUPT_REPLY|MPTSAS_HOST_INTERRUPT_DOORBELL)

#define MPTSAS_REPLY_ADDRESS_BIT 0x80000000U
#define MPTSAS_SGE_LAST 0x80000000U
#define MPTSAS_SGE_END_BUFFER 0x40000000U
#define MPTSAS_SGE_SIMPLE 0x10000000U
#define MPTSAS_SGE_END_LIST 0x01000000U
#define MPTSAS_SGE_HOST_TO_IOC 0x04000000U
#define MPTSAS_SGE_LENGTH_MASK 0x00ffffffU

#define MPTSAS_CONTROL_WRITE 0x01000000U
#define MPTSAS_CONTROL_READ 0x02000000U
#define MPTSAS_SCSI_STATE_AUTOSENSE_VALID 0x01U
#define MPTSAS_SCSI_GOOD 0x00U
#define MPTSAS_SCSI_CHECK 0x02U
#define MPTSAS_SCSI_BUSY 0x08U
#define MPTSAS_SCSI_RESERVATION_CONFLICT 0x18U
#define MPTSAS_IOC_STATUS_MASK 0x7fffU
#define MPTSAS_IOC_SUCCESS 0x0000U
#define MPTSAS_IOC_BUSY 0x0002U
#define MPTSAS_IOC_RECOVERED_ERROR 0x0040U
#define MPTSAS_IOC_DEVICE_NOT_THERE 0x0043U
#define MPTSAS_IOC_DATA_UNDERRUN 0x0045U

typedef struct mptsas_sge{
	uint32_t flags_length;
	union{
		uint32_t address32;
		uint64_t address64;
	}__attribute__((packed));
}__attribute__((packed))mptsas_sge;

typedef struct mptsas_request_header{
	uint8_t reserved[2];
	uint8_t chain_offset;
	uint8_t function;
	uint8_t reserved1[3];
	uint8_t message_flags;
	uint32_t context;
}__attribute__((packed))mptsas_request_header;

typedef struct mptsas_default_reply{
	uint8_t reserved[2];
	uint8_t message_length;
	uint8_t function;
	uint8_t reserved1[3];
	uint8_t message_flags;
	uint32_t context;
	uint8_t reserved2[2];
	uint16_t ioc_status;
	uint32_t ioc_log_info;
}__attribute__((packed))mptsas_default_reply;

typedef struct mptsas_scsi_request{
	uint8_t target;
	uint8_t bus;
	uint8_t chain_offset;
	uint8_t function;
	uint8_t cdb_length;
	uint8_t sense_length;
	uint8_t reserved;
	uint8_t message_flags;
	uint32_t context;
	uint8_t lun[8];
	uint32_t control;
	uint8_t cdb[16];
	uint32_t data_length;
	uint32_t sense_address;
}__attribute__((packed))mptsas_scsi_request;

typedef struct mptsas_scsi_reply{
	uint8_t target;
	uint8_t bus;
	uint8_t message_length;
	uint8_t function;
	uint8_t cdb_length;
	uint8_t sense_length;
	uint8_t reserved;
	uint8_t message_flags;
	uint32_t context;
	uint8_t scsi_status;
	uint8_t scsi_state;
	uint16_t ioc_status;
	uint32_t ioc_log_info;
	uint32_t transfer_count;
	uint32_t sense_count;
	uint32_t response_info;
	uint16_t task_tag;
	uint16_t reserved1;
}__attribute__((packed))mptsas_scsi_reply;

typedef struct mptsas_ioc_init{
	uint8_t who_init;
	uint8_t reserved;
	uint8_t chain_offset;
	uint8_t function;
	uint8_t flags;
	uint8_t max_devices;
	uint8_t max_buses;
	uint8_t message_flags;
	uint32_t context;
	uint16_t reply_frame_size;
	uint8_t reserved1[2];
	uint32_t host_mfa_high;
	uint32_t sense_buffer_high;
	uint32_t reply_fifo_signal;
	mptsas_sge host_page_buffer;
	uint16_t message_version;
	uint16_t header_version;
}__attribute__((packed))mptsas_ioc_init;

typedef struct mptsas_ioc_facts{
	uint8_t reserved[2];
	uint8_t chain_offset;
	uint8_t function;
	uint8_t reserved1[3];
	uint8_t message_flags;
	uint32_t context;
}__attribute__((packed))mptsas_ioc_facts;

typedef struct mptsas_port_facts{
	uint8_t reserved[2];
	uint8_t chain_offset;
	uint8_t function;
	uint8_t reserved1[2];
	uint8_t port;
	uint8_t message_flags;
	uint32_t context;
}__attribute__((packed))mptsas_port_facts;

typedef struct mptsas_ioc_facts_reply{
	uint16_t message_version;
	uint8_t message_length;
	uint8_t function;
	uint16_t header_version;
	uint8_t ioc_number;
	uint8_t message_flags;
	uint32_t context;
	uint16_t exceptions;
	uint16_t ioc_status;
	uint32_t log_info;
	uint8_t max_chain_depth;
	uint8_t who_init;
	uint8_t block_size;
	uint8_t flags;
	uint16_t reply_queue_depth;
	uint16_t request_frame_size;
	uint16_t reserved_version;
	uint16_t product_id;
	uint32_t host_mfa_high;
	uint16_t global_credits;
	uint8_t ports;
	uint8_t event_state;
	uint32_t sense_buffer_high;
	uint16_t reply_frame_size;
	uint8_t max_devices;
	uint8_t max_buses;
	uint8_t reserved_tail[32];
}__attribute__((packed))mptsas_ioc_facts_reply;

static_assert(sizeof(mptsas_sge)==12,"MPT SAS SGE size mismatch");
static_assert(sizeof(mptsas_request_header)==12,"MPT SAS request header size mismatch");
static_assert(sizeof(mptsas_default_reply)==20,"MPT SAS default reply size mismatch");
static_assert(sizeof(mptsas_scsi_request)==48,"MPT SAS SCSI request size mismatch");
static_assert(sizeof(mptsas_scsi_reply)==36,"MPT SAS SCSI reply size mismatch");
static_assert(sizeof(mptsas_ioc_init)==44,"MPT SAS IOC init size mismatch");
static_assert(sizeof(mptsas_ioc_facts)==12,"MPT SAS IOC facts size mismatch");
static_assert(sizeof(mptsas_port_facts)==12,"MPT SAS port facts size mismatch");
static_assert(sizeof(mptsas_ioc_facts_reply)==80,"MPT SAS IOC facts reply size mismatch");

#endif
