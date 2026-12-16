/* SPDX-License-Identifier: GPL-2.0-only */
/* Iris HFI gen2 wire format: identifiers and fixed structures only. */
#ifndef QCOM_VCODEC_HFI_GEN2_H
#define QCOM_VCODEC_HFI_GEN2_H

#include<stdint.h>

/* Commands 0x0100xxxx. */
#define HFI2_CMD_INIT 0x01000001U
#define HFI2_CMD_POWER_COLLAPSE 0x01000002U
#define HFI2_CMD_OPEN 0x01000003U
#define HFI2_CMD_CLOSE 0x01000004U
#define HFI2_CMD_START 0x01000005U
#define HFI2_CMD_STOP 0x01000006U
#define HFI2_CMD_DRAIN 0x01000007U
#define HFI2_CMD_RESUME 0x01000008U
#define HFI2_CMD_BUFFER 0x01000009U
#define HFI2_CMD_SUBSCRIBE_MODE 0x0100000bU
#define HFI2_CMD_SETTINGS_CHANGE 0x0100000cU
#define HFI2_CMD_PAUSE 0x01000011U
/* Properties 0x0300xxxx, session errors 0x0400xxxx, system errors 0x0500xxxx, information 0x0600xxxx. */
#define HFI2_PROP_IMAGE_VERSION 0x03000001U
#define HFI2_TYPE_CLASS(type) ((type)&0xff000000U)
#define HFI2_CLASS_CMD 0x01000000U
#define HFI2_CLASS_PROP 0x03000000U
#define HFI2_CLASS_SESSION_ERROR 0x04000000U
#define HFI2_CLASS_SYSTEM_ERROR 0x05000000U
#define HFI2_CLASS_INFO 0x06000000U
#define HFI2_SYS_ERROR_WD_TIMEOUT 0x05000001U

/* Host flags. */
#define HFI2_HOST_INTR_REQUIRED 0x1U
#define HFI2_HOST_RESPONSE_REQUIRED 0x2U
#define HFI2_HOST_NON_DISCARDABLE 0x4U
#define HFI2_HOST_GET_PROPERTY 0x8U
/* Firmware flags. */
#define HFI2_FW_SUCCESS 0x1U
#define HFI2_FW_INFORMATION 0x2U
#define HFI2_FW_SESSION_ERROR 0x4U
#define HFI2_FW_SYSTEM_ERROR 0x8U

/* Ports. */
#define HFI2_PORT_NONE 0U
#define HFI2_PORT_BITSTREAM 1U
#define HFI2_PORT_RAW 2U

/* Payload types. */
#define HFI2_PAYLOAD_NONE 0x0U
#define HFI2_PAYLOAD_U32 0x1U
#define HFI2_PAYLOAD_S32 0x2U
#define HFI2_PAYLOAD_U64 0x3U
#define HFI2_PAYLOAD_STRUCTURE 0x4U
#define HFI2_PAYLOAD_U32_ARRAY 0x5U

typedef struct hfi2_header{
	uint32_t size;		/* bytes, header and all packets */
	uint32_t session_id;	/* 0 for system */
	uint32_t header_id;
	uint32_t reserved[4];
	uint32_t num_packets;
}hfi2_header;

typedef struct hfi2_packet{
	uint32_t size;		/* bytes, this packet and its payload */
	uint32_t type;
	uint32_t flags;
	uint32_t payload_info;
	uint32_t port;
	uint32_t packet_id;
	uint32_t reserved[2];
}hfi2_packet;

_Static_assert(sizeof(hfi2_header)==32,"gen2 header");
_Static_assert(sizeof(hfi2_packet)==32,"gen2 packet");

/*
 * A received gen2 message is well formed: the header size matches, every
 * packet covers its own header, and the packets add up to exactly the
 * header's size with num_packets of them.
 */
extern int hfi2_check_msg(const void*msg,size_t bytes);
/* The packet at a byte offset of a checked message; NULL past the end. */
extern const hfi2_packet*hfi2_packet_at(const void*msg,size_t bytes,size_t*offset);

#endif
