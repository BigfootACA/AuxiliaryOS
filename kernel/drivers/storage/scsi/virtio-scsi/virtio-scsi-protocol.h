/*
 * Copyright IBM Corp. 2010
 * Copyright Red Hat, Inc. 2011
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * VirtIO SCSI protocol definitions.
 */

#ifndef _KERNEL_DRIVERS_STORAGE_SCSI_VIRTIO_SCSI_PROTOCOL_H
#define _KERNEL_DRIVERS_STORAGE_SCSI_VIRTIO_SCSI_PROTOCOL_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>

#define VIRTIO_ID_SCSI 8U

#define VIRTIO_SCSI_CONTROL_QUEUE 0U
#define VIRTIO_SCSI_EVENT_QUEUE   1U
#define VIRTIO_SCSI_REQUEST_QUEUE 2U

#define VIRTIO_SCSI_CDB_SIZE   32U
#define VIRTIO_SCSI_SENSE_SIZE 96U
#define VIRTIO_SCSI_T_TMF 0U
#define VIRTIO_SCSI_T_TMF_ABORT_TASK 0U
#define VIRTIO_SCSI_T_TMF_LOGICAL_UNIT_RESET 5U

#define VIRTIO_SCSI_F_HOTPLUG 1U
#define VIRTIO_SCSI_F_CHANGE  2U

#define VIRTIO_SCSI_S_OK                0U
#define VIRTIO_SCSI_S_OVERRUN           1U
#define VIRTIO_SCSI_S_ABORTED           2U
#define VIRTIO_SCSI_S_BAD_TARGET        3U
#define VIRTIO_SCSI_S_RESET             4U
#define VIRTIO_SCSI_S_BUSY              5U
#define VIRTIO_SCSI_S_TRANSPORT_FAILURE 6U
#define VIRTIO_SCSI_S_TARGET_FAILURE    7U
#define VIRTIO_SCSI_S_NEXUS_FAILURE     8U
#define VIRTIO_SCSI_S_FAILURE           9U
#define VIRTIO_SCSI_S_FUNCTION_SUCCEEDED 10U
#define VIRTIO_SCSI_S_INCORRECT_LUN     12U

#define VIRTIO_SCSI_S_SIMPLE 0U

#define VIRTIO_SCSI_T_EVENTS_MISSED   0x80000000U
#define VIRTIO_SCSI_T_NO_EVENT        0U
#define VIRTIO_SCSI_T_TRANSPORT_RESET 1U
#define VIRTIO_SCSI_T_ASYNC_NOTIFY    2U
#define VIRTIO_SCSI_T_PARAM_CHANGE    3U

#define VIRTIO_SCSI_EVT_RESET_HARD    0U
#define VIRTIO_SCSI_EVT_RESET_RESCAN  1U
#define VIRTIO_SCSI_EVT_RESET_REMOVED 2U

typedef struct virtio_scsi_cmd_request{
	uint8_t lun[8];
	uint64_t tag;
	uint8_t task_attr;
	uint8_t priority;
	uint8_t command_reference_number;
	uint8_t cdb[VIRTIO_SCSI_CDB_SIZE];
}cdecl_attr_packed virtio_scsi_cmd_request;

typedef struct virtio_scsi_cmd_response{
	uint32_t sense_length;
	uint32_t residual;
	uint16_t status_qualifier;
	uint8_t status;
	uint8_t response;
	uint8_t sense[VIRTIO_SCSI_SENSE_SIZE];
}cdecl_attr_packed virtio_scsi_cmd_response;

typedef struct virtio_scsi_event{
	uint32_t event;
	uint8_t lun[8];
	uint32_t reason;
}cdecl_attr_packed virtio_scsi_event;

typedef struct virtio_scsi_ctrl_tmf_request{
	uint32_t type;
	uint32_t subtype;
	uint8_t lun[8];
	uint64_t tag;
}cdecl_attr_packed virtio_scsi_ctrl_tmf_request;

typedef struct virtio_scsi_ctrl_tmf_response{
	uint8_t response;
}cdecl_attr_packed virtio_scsi_ctrl_tmf_response;

typedef struct virtio_scsi_config{
	uint32_t num_queues;
	uint32_t segment_max;
	uint32_t max_sectors;
	uint32_t commands_per_lun;
	uint32_t event_info_size;
	uint32_t sense_size;
	uint32_t cdb_size;
	uint16_t max_channel;
	uint16_t max_target;
	uint32_t max_lun;
}cdecl_attr_packed virtio_scsi_config;

static_assert(sizeof(virtio_scsi_cmd_request)==51,"VirtIO SCSI command request size mismatch");
static_assert(sizeof(virtio_scsi_cmd_response)==108,"VirtIO SCSI command response size mismatch");
static_assert(sizeof(virtio_scsi_event)==16,"VirtIO SCSI event size mismatch");
static_assert(sizeof(virtio_scsi_config)==36,"VirtIO SCSI configuration size mismatch");
static_assert(sizeof(virtio_scsi_ctrl_tmf_request)==24,"VirtIO SCSI TMF request size mismatch");
static_assert(sizeof(virtio_scsi_ctrl_tmf_response)==1,"VirtIO SCSI TMF response size mismatch");

#endif
