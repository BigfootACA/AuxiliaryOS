/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * RNDIS protocol definitions ported from Linux include/linux/rndis.h and
 * include/linux/usb/rndis_host.h.
 * Copyright (C) 2005 by David Brownell.
 */

#ifndef _KERNEL_DRIVERS_NET_USB_RNDIS_HOST_PROTOCOL_H
#define _KERNEL_DRIVERS_NET_USB_RNDIS_HOST_PROTOCOL_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>

#define USB_DT_CS_INTERFACE 0x24U
#define USB_CDC_UNION_TYPE  0x06U
#define USB_CDC_SEND_ENCAPSULATED_COMMAND 0x00U
#define USB_CDC_GET_ENCAPSULATED_RESPONSE 0x01U
#define USB_CDC_SUBCLASS_ACM 0x02U
#define USB_CDC_PROTOCOL_VENDOR 0xffU

#define RNDIS_MAJOR_VERSION 1U
#define RNDIS_MINOR_VERSION 0U

#define RNDIS_MSG_COMPLETION 0x80000000U
#define RNDIS_MSG_PACKET     0x00000001U
#define RNDIS_MSG_INIT       0x00000002U
#define RNDIS_MSG_INIT_C     (RNDIS_MSG_INIT|RNDIS_MSG_COMPLETION)
#define RNDIS_MSG_HALT       0x00000003U
#define RNDIS_MSG_QUERY      0x00000004U
#define RNDIS_MSG_QUERY_C    (RNDIS_MSG_QUERY|RNDIS_MSG_COMPLETION)
#define RNDIS_MSG_SET        0x00000005U
#define RNDIS_MSG_SET_C      (RNDIS_MSG_SET|RNDIS_MSG_COMPLETION)
#define RNDIS_MSG_RESET      0x00000006U
#define RNDIS_MSG_RESET_C    (RNDIS_MSG_RESET|RNDIS_MSG_COMPLETION)
#define RNDIS_MSG_INDICATE   0x00000007U
#define RNDIS_MSG_KEEPALIVE  0x00000008U
#define RNDIS_MSG_KEEPALIVE_C (RNDIS_MSG_KEEPALIVE|RNDIS_MSG_COMPLETION)

#define RNDIS_STATUS_SUCCESS          0x00000000U
#define RNDIS_STATUS_MEDIA_CONNECT    0x4001000bU
#define RNDIS_STATUS_MEDIA_DISCONNECT 0x4001000cU

#define RNDIS_PHYSICAL_MEDIUM_UNSPECIFIED 0x00000000U
#define RNDIS_PHYSICAL_MEDIUM_WIRELESS_LAN 0x00000001U

#define RNDIS_PACKET_TYPE_DIRECTED      0x00000001U
#define RNDIS_PACKET_TYPE_ALL_MULTICAST 0x00000004U
#define RNDIS_PACKET_TYPE_BROADCAST     0x00000008U
#define RNDIS_PACKET_TYPE_PROMISCUOUS   0x00000020U
#define RNDIS_DEFAULT_FILTER \
	(RNDIS_PACKET_TYPE_DIRECTED|RNDIS_PACKET_TYPE_BROADCAST|RNDIS_PACKET_TYPE_ALL_MULTICAST|RNDIS_PACKET_TYPE_PROMISCUOUS)

#define RNDIS_OID_GEN_CURRENT_PACKET_FILTER 0x0001010eU
#define RNDIS_OID_GEN_PHYSICAL_MEDIUM       0x00010202U
#define RNDIS_OID_802_3_PERMANENT_ADDRESS   0x01010101U

#define RNDIS_CONTROL_BUFFER_SIZE 1025U
#define RNDIS_CONTROL_POLLS       10U
#define RNDIS_CONTROL_POLL_MS     40U
#define RNDIS_MAX_TRANSFER_SIZE   0x4000U

typedef struct rndis_msg_header{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
	uint32_t status;
}cdecl_attr_packed rndis_msg_header;

typedef struct rndis_data_header{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t data_offset;
	uint32_t data_len;
	uint32_t oob_data_offset;
	uint32_t oob_data_len;
	uint32_t num_oob;
	uint32_t packet_data_offset;
	uint32_t packet_data_len;
	uint32_t vc_handle;
	uint32_t reserved;
}cdecl_attr_packed rndis_data_header;

typedef struct rndis_init_message{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
	uint32_t major_version;
	uint32_t minor_version;
	uint32_t max_transfer_size;
}cdecl_attr_packed rndis_init_message;

typedef struct rndis_init_complete{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
	uint32_t status;
	uint32_t major_version;
	uint32_t minor_version;
	uint32_t device_flags;
	uint32_t medium;
	uint32_t max_packets_per_message;
	uint32_t max_transfer_size;
	uint32_t packet_alignment;
	uint32_t af_list_offset;
	uint32_t af_list_size;
}cdecl_attr_packed rndis_init_complete;

typedef struct rndis_halt_message{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
}cdecl_attr_packed rndis_halt_message;

typedef struct rndis_query_message{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
	uint32_t oid;
	uint32_t len;
	uint32_t offset;
	uint32_t handle;
}cdecl_attr_packed rndis_query_message;

typedef struct rndis_query_complete{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
	uint32_t status;
	uint32_t len;
	uint32_t offset;
}cdecl_attr_packed rndis_query_complete;

typedef struct rndis_set_message{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
	uint32_t oid;
	uint32_t len;
	uint32_t offset;
	uint32_t handle;
}cdecl_attr_packed rndis_set_message;

typedef struct rndis_indicate_message{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t status;
	uint32_t length;
	uint32_t offset;
	uint32_t diagnostic_status;
	uint32_t error_offset;
	uint32_t message;
}cdecl_attr_packed rndis_indicate_message;

typedef struct rndis_keepalive_message{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
}cdecl_attr_packed rndis_keepalive_message;

typedef struct rndis_keepalive_complete{
	uint32_t msg_type;
	uint32_t msg_len;
	uint32_t request_id;
	uint32_t status;
}cdecl_attr_packed rndis_keepalive_complete;

typedef struct rndis_cdc_union_descriptor{
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bDescriptorSubtype;
	uint8_t bMasterInterface0;
	uint8_t bSlaveInterface0;
}cdecl_attr_packed rndis_cdc_union_descriptor;

static_assert(sizeof(rndis_msg_header)==16,"RNDIS message header size mismatch");
static_assert(sizeof(rndis_data_header)==44,"RNDIS data header size mismatch");
static_assert(sizeof(rndis_init_message)==24,"RNDIS initialize message size mismatch");
static_assert(sizeof(rndis_init_complete)==52,"RNDIS initialize completion size mismatch");
static_assert(sizeof(rndis_halt_message)==12,"RNDIS halt message size mismatch");
static_assert(sizeof(rndis_query_message)==28,"RNDIS query message size mismatch");
static_assert(sizeof(rndis_query_complete)==24,"RNDIS query completion size mismatch");
static_assert(sizeof(rndis_set_message)==28,"RNDIS set message size mismatch");
static_assert(sizeof(rndis_keepalive_complete)==16,"RNDIS keepalive completion size mismatch");
static_assert(sizeof(rndis_cdc_union_descriptor)==5,"RNDIS CDC union descriptor size mismatch");

#endif
