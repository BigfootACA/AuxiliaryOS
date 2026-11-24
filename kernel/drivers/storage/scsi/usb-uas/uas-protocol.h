/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * USB Attached SCSI information-unit definitions
 */

#ifndef _KERNEL_DRIVERS_STORAGE_SCSI_USB_UAS_PROTOCOL_H
#define _KERNEL_DRIVERS_STORAGE_SCSI_USB_UAS_PROTOCOL_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<kernel/storage/scsi.h>

#define UAS_IU_COMMAND     0x01U
#define UAS_IU_STATUS      0x03U
#define UAS_IU_RESPONSE    0x04U
#define UAS_IU_READ_READY  0x06U
#define UAS_IU_WRITE_READY 0x07U
#define UAS_IU_TASK_MANAGEMENT 0x05U
#define UAS_IU_TASK_RESPONSE  0x04U

#define UAS_PIPE_COMMAND  1U
#define UAS_PIPE_STATUS   2U
#define UAS_PIPE_DATA_IN  3U
#define UAS_PIPE_DATA_OUT 4U

#define UAS_RESPONSE_INCORRECT_LUN  0x09U
#define UAS_RESPONSE_OVERLAPPED_TAG 0x0aU
#define UAS_TASK_ABORT              0x01U
#define UAS_RESPONSE_TMF_SUCCEEDED  0x08U
#define UAS_RESPONSE_TMF_FAILED     0x05U

typedef struct cdecl_attr_packed uas_iu{
	uint8_t id;
	uint8_t reserved;
	uint16_t tag;
}uas_iu;

typedef struct cdecl_attr_packed uas_command_iu{
	uint8_t id;
	uint8_t reserved1;
	uint16_t tag;
	uint8_t priority_attribute;
	uint8_t reserved5;
	uint8_t additional_cdb_length;
	uint8_t reserved7;
	uint8_t lun[8];
	uint8_t cdb[SCSI_MAX_CDB_SIZE];
}uas_command_iu;

typedef struct cdecl_attr_packed uas_sense_iu{
	uint8_t id;
	uint8_t reserved1;
	uint16_t tag;
	uint16_t status_qualifier;
	uint8_t status;
	uint8_t reserved7[7];
	uint16_t sense_length;
	uint8_t sense[SCSI_SENSE_SIZE];
}uas_sense_iu;

typedef struct cdecl_attr_packed uas_response_iu{
	uint8_t id;
	uint8_t reserved1;
	uint16_t tag;
	uint8_t additional_response[3];
	uint8_t response_code;
}uas_response_iu;

typedef struct cdecl_attr_packed uas_task_management_iu{
	uint8_t id;
	uint8_t reserved1;
	uint16_t tag;
	uint8_t function;
	uint8_t reserved5;
	uint16_t task_tag;
	uint8_t lun[8];
}uas_task_management_iu;

typedef struct cdecl_attr_packed uas_pipe_usage_descriptor{
	uint8_t length;
	uint8_t descriptor_type;
	uint8_t pipe_id;
	uint8_t reserved;
}uas_pipe_usage_descriptor;

static_assert(sizeof(uas_iu)==4,"UAS IU header size mismatch");
static_assert(sizeof(uas_command_iu)==32,"UAS Command IU size mismatch");
static_assert(sizeof(uas_sense_iu)==48,"UAS Sense IU size mismatch");
static_assert(sizeof(uas_response_iu)==8,"UAS Response IU size mismatch");
static_assert(sizeof(uas_task_management_iu)==16,"UAS Task Management IU size mismatch");
static_assert(sizeof(uas_pipe_usage_descriptor)==4,"UAS Pipe Usage descriptor size mismatch");

#endif
