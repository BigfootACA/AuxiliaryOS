/* SPDX-License-Identifier: GPL-2.0-only */
/* Iris HFI gen2 wire format, and the encoders and checks for it. */
#ifndef QCOM_VCODEC_HFI_GEN2_H
#define QCOM_VCODEC_HFI_GEN2_H

#include<stdbool.h>
#include<stddef.h>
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
#define HFI2_PROP_INTRA_FRAME_POWER_COLLAPSE 0x03000002U
#define HFI2_PROP_CODEC 0x03000100U
#define HFI2_PROP_COLOR_FORMAT 0x03000101U
#define HFI2_PROP_BITSTREAM_RESOLUTION 0x03000103U
#define HFI2_PROP_LINEAR_STRIDE_SCANLINE 0x03000104U
#define HFI2_PROP_CROP_OFFSETS 0x03000105U
#define HFI2_PROP_PROFILE 0x03000107U
#define HFI2_PROP_LEVEL 0x03000108U
#define HFI2_PROP_TIER 0x03000109U
#define HFI2_PROP_STAGE 0x0300010aU
#define HFI2_PROP_PIPE 0x0300010bU
#define HFI2_PROP_FRAME_RATE 0x0300010cU
#define HFI2_PROP_LUMA_CHROMA_BIT_DEPTH 0x0300010fU
#define HFI2_PROP_CODED_FRAMES 0x03000120U
#define HFI2_PROP_BUFFER_HOST_MAX_COUNT 0x03000123U
#define HFI2_PROP_BUFFER_FW_MIN_OUTPUT_COUNT 0x03000124U
#define HFI2_PROP_PIC_ORDER_CNT_TYPE 0x03000128U
#define HFI2_PROP_RATE_CONTROL 0x0300012aU
#define HFI2_PROP_QP_PACKED 0x0300012eU
#define HFI2_PROP_MIN_QP_PACKED 0x0300012fU
#define HFI2_PROP_MAX_QP_PACKED 0x03000130U
#define HFI2_PROP_LTR_COUNT 0x03000134U
#define HFI2_PROP_LTR_MARK 0x03000135U
#define HFI2_PROP_LTR_USE 0x03000136U
#define HFI2_PROP_TOTAL_BITRATE 0x0300013bU
#define HFI2_PROP_MAX_GOP_FRAMES 0x03000146U
#define HFI2_PROP_SIGNAL_COLOR_INFO 0x03000155U
#define HFI2_PROP_DECODE_ORDER_OUTPUT 0x0300015bU
#define HFI2_PROP_PICTURE_TYPE 0x03000162U
#define HFI2_PROP_DEC_DEFAULT_HEADER 0x03000168U
#define HFI2_PROP_NO_OUTPUT 0x0300016aU
#define HFI2_PROP_WORST_COMPRESSION_RATIO 0x03000174U
#define HFI2_PROP_WORST_COMPLEXITY_FACTOR 0x03000175U
#define HFI2_PROP_RAW_RESOLUTION 0x03000178U
#define HFI2_PROP_REQUEST_SYNC_FRAME 0x03000145U
#define HFI2_PROP_SEQ_HEADER_MODE 0x03000149U
#define HFI2_SYNC_FRAME_WITH_PREFIX_SEQ_HDR 2U
#define HFI2_PROP_OPB_ENABLE 0x03000184U
#define HFI2_PROP_COMV_BUFFER_COUNT 0x03000193U
#define HFI2_ERROR_UNKNOWN_SESSION 0x04000001U
#define HFI2_ERROR_MAX_SESSIONS 0x04000002U
#define HFI2_ERROR_FATAL 0x04000003U
#define HFI2_ERROR_INVALID_STATE 0x04000004U
#define HFI2_ERROR_INSUFFICIENT_RESOURCES 0x04000005U
#define HFI2_ERROR_BUFFER_NOT_SET 0x04000006U
#define HFI2_ERROR_STREAM_UNSUPPORTED 0x04000008U
#define HFI2_SYS_ERROR_WD_TIMEOUT 0x05000001U
#define HFI2_INFO_UNSUPPORTED 0x06000001U
#define HFI2_INFO_DATA_CORRUPT 0x06000002U
#define HFI2_INFO_BUFFER_OVERFLOW 0x06000004U
#define HFI2_INFO_DRAIN_LAST 0x06000006U
#define HFI2_INFO_PSC_LAST 0x06000007U
#define HFI2_TYPE_CLASS(type) ((type)&0xff000000U)
#define HFI2_CLASS_CMD 0x01000000U
#define HFI2_CLASS_PROP 0x03000000U
#define HFI2_CLASS_SESSION_ERROR 0x04000000U
#define HFI2_CLASS_SYSTEM_ERROR 0x05000000U
#define HFI2_CLASS_INFO 0x06000000U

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
#define HFI2_PAYLOAD_S64 0x4U
#define HFI2_PAYLOAD_STRUCTURE 0x5U
#define HFI2_PAYLOAD_BLOB 0x6U
#define HFI2_PAYLOAD_STRING 0x7U
#define HFI2_PAYLOAD_Q16 0x8U
#define HFI2_PAYLOAD_U32_ENUM 0x9U
#define HFI2_PAYLOAD_32_PACKED 0xaU
#define HFI2_PAYLOAD_U32_ARRAY 0xbU
#define HFI2_PAYLOAD_S32_ARRAY 0xcU
#define HFI2_PAYLOAD_64_PACKED 0xdU

#define HFI2_VIDEO_ARCH_LX 0x1U
/* CMD_SUBSCRIBE_MODE: the first payload word. */
#define HFI2_MODE_PORT_SETTINGS_CHANGE 0x1U
#define HFI2_MODE_PROPERTY 0x2U
/* PROP_CODEC values. */
#define HFI2_CODEC_DECODE_AVC 1U
#define HFI2_CODEC_ENCODE_AVC 2U
#define HFI2_CODEC_DECODE_HEVC 3U
#define HFI2_CODEC_ENCODE_HEVC 4U
#define HFI2_CODEC_DECODE_VP9 5U
#define HFI2_CODEC_DECODE_AV1 7U
/* PROP_PICTURE_TYPE bits. */
#define HFI2_PICTURE_IDR 0x1U
#define HFI2_PICTURE_P 0x2U
#define HFI2_PICTURE_B 0x4U
#define HFI2_PICTURE_I 0x8U
#define HFI2_PICTURE_CRA 0x10U
#define HFI2_PICTURE_BLA 0x20U
#define HFI2_PICTURE_NOSHOW 0x40U
/* PROP_COLOR_FORMAT values. */
#define HFI2_COLOR_FMT_NV12 1U
#define HFI2_COLOR_FMT_P010 3U
/* Buffer types. */
#define HFI2_BUFFER_BITSTREAM 0x1U
#define HFI2_BUFFER_RAW 0x2U
#define HFI2_BUFFER_METADATA 0x3U
#define HFI2_BUFFER_SUBCACHE 0x4U
#define HFI2_BUFFER_PARTIAL_DATA 0x5U
#define HFI2_BUFFER_DPB 0x6U
#define HFI2_BUFFER_BIN 0x7U
#define HFI2_BUFFER_LINE 0x8U
#define HFI2_BUFFER_ARP 0x9U
#define HFI2_BUFFER_COMV 0xaU
#define HFI2_BUFFER_NON_COMV 0xbU
#define HFI2_BUFFER_PERSIST 0xcU
#define HFI2_BUFFER_VPSS 0xdU
/* Buffer flags, host and firmware. */
#define HFI2_BUF_HOST_RELEASE 0x1U
#define HFI2_BUF_HOST_READONLY 0x10U
#define HFI2_BUF_HOST_CODEC_CONFIG 0x100U
#define HFI2_BUF_HOST_CB_NON_SECURE 0x200U
#define HFI2_BUF_FW_RELEASE_DONE 0x1U
#define HFI2_BUF_FW_READONLY 0x10U
#define HFI2_BUF_FW_LAST 0x10000000U
#define HFI2_BUF_FW_PSC_LAST 0x20000000U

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

/* CMD_BUFFER payload. */
typedef struct hfi2_buffer{
	uint32_t type;
	uint32_t index;
	uint64_t base_address;	/* 4 KiB aligned */
	uint32_t addr_offset;
	uint32_t buffer_size;
	uint32_t data_offset;
	uint32_t data_size;
	uint64_t timestamp;	/* ns */
	uint32_t flags;
	uint32_t reserved[5];
}hfi2_buffer;

/* A debug queue packet: this header, then text. */
typedef struct hfi2_debug_header{
	uint32_t size;
	uint32_t debug_level;
	uint32_t reserved[2];
}hfi2_debug_header;

_Static_assert(sizeof(hfi2_header)==32,"gen2 header");
_Static_assert(sizeof(hfi2_packet)==32,"gen2 packet");
_Static_assert(sizeof(hfi2_buffer)==64,"gen2 buffer");
_Static_assert(sizeof(hfi2_debug_header)==16,"gen2 debug header");

/* Who a command message is for, and the identifiers it carries. */
typedef struct hfi2_ids{
	uint32_t session_id,header_id,packet_id;
}hfi2_ids;

/*
 * Message building: hfi2_begin() writes an empty header into buf, and each
 * hfi2_append() adds a packet from a template (its size is filled in) and
 * updates the header. ENOSPC when cap or VCODEC_PKT_MAX would be passed.
 */
extern int hfi2_begin(void*buf,size_t cap,uint32_t session_id,uint32_t header_id);
extern int hfi2_append(void*buf,size_t cap,const hfi2_packet*tmpl,const void*payload,size_t bytes);

/* Whole command messages. */
extern int hfi2_cmd_sys_init(void*buf,size_t cap,uint32_t header_id,uint32_t packet_id);
extern int hfi2_cmd_power_collapse(void*buf,size_t cap,uint32_t header_id,uint32_t packet_id);
/*
 * OPEN, CLOSE, START, STOP, DRAIN, PAUSE and RESUME with the flags and payload
 * each takes; arg is what RESUME resumes from (CMD_SETTINGS_CHANGE or
 * CMD_DRAIN). OPEN goes out on session 0 and names the new session in its
 * payload.
 */
extern int hfi2_cmd_session(void*buf,size_t cap,const hfi2_ids*ids,uint32_t type,uint32_t port,uint32_t arg);
extern int hfi2_cmd_buffer(void*buf,size_t cap,const hfi2_ids*ids,uint32_t port,const hfi2_buffer*b);
/* mode is HFI2_MODE_*, followed by n property ids. */
extern int hfi2_cmd_subscribe(void*buf,size_t cap,const hfi2_ids*ids,uint32_t port,uint32_t mode,
	const uint32_t*props,unsigned n);
/* A property set to n words; its payload type comes from the property. */
extern int hfi2_cmd_property(void*buf,size_t cap,const hfi2_ids*ids,uint32_t prop,uint32_t port,
	const uint32_t*value,unsigned n);
/* The payload type a known property is set with; HFI2_PAYLOAD_NONE when unknown. */
extern uint32_t hfi2_prop_payload(uint32_t prop);

/*
 * A received gen2 message is well formed: the header size matches, every
 * packet covers its own header, and the packets add up to exactly the
 * header's size with num_packets of them. Only the last packet may end
 * off a dword boundary.
 */
extern int hfi2_check_msg(const void*msg,size_t bytes);
/* The packet at a byte offset of a checked message; NULL past the end. */
extern const hfi2_packet*hfi2_packet_at(const void*msg,size_t bytes,size_t*offset);
/*
 * One packet of a checked message carries the payload its payload type
 * needs, and a known property's payload has that property's width.
 */
extern int hfi2_check_packet(const hfi2_packet*pkt);
/* The payload of a checked packet and its size; NULL when it has none. */
extern const void*hfi2_payload(const hfi2_packet*pkt,size_t*bytes);

#endif
