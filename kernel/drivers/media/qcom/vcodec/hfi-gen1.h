/* SPDX-License-Identifier: GPL-2.0-only */
/* Venus HFI (gen1) wire format, and the encoders and checks for it. */
#ifndef QCOM_VCODEC_HFI_GEN1_H
#define QCOM_VCODEC_HFI_GEN1_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

/* System commands. */
#define HFI1_CMD_SYS_INIT 0x10001U
#define HFI1_CMD_SYS_PC_PREP 0x10002U
#define HFI1_CMD_SYS_SET_RESOURCE 0x10003U
#define HFI1_CMD_SYS_RELEASE_RESOURCE 0x10004U
#define HFI1_CMD_SYS_SET_PROPERTY 0x10005U
#define HFI1_CMD_SYS_GET_PROPERTY 0x10006U
#define HFI1_CMD_SYS_SESSION_INIT 0x10007U
#define HFI1_CMD_SYS_SESSION_END 0x10008U
#define HFI1_CMD_SYS_SET_BUFFERS 0x10009U
#define HFI1_CMD_SYS_SESSION_ABORT 0x210001U
#define HFI1_CMD_SYS_PING 0x210002U
/* Session commands. */
#define HFI1_CMD_SESSION_SET_PROPERTY 0x11001U
#define HFI1_CMD_SESSION_SET_BUFFERS 0x11002U
#define HFI1_CMD_SESSION_LOAD_RESOURCES 0x211001U
#define HFI1_CMD_SESSION_START 0x211002U
#define HFI1_CMD_SESSION_STOP 0x211003U
#define HFI1_CMD_SESSION_EMPTY_BUFFER 0x211004U
#define HFI1_CMD_SESSION_FILL_BUFFER 0x211005U
#define HFI1_CMD_SESSION_FLUSH 0x211008U
#define HFI1_CMD_SESSION_GET_PROPERTY 0x211009U
#define HFI1_CMD_SESSION_RELEASE_BUFFERS 0x21100bU
#define HFI1_CMD_SESSION_RELEASE_RESOURCES 0x21100cU
#define HFI1_CMD_SESSION_CONTINUE 0x21100dU
/* Messages: not a fixed offset from their command (hfi1_answer()). */
#define HFI1_MSG_SYS_INIT 0x20001U
#define HFI1_MSG_SYS_PC_PREP 0x20002U
#define HFI1_MSG_SYS_RELEASE_RESOURCE 0x20003U
#define HFI1_MSG_SYS_DEBUG 0x20004U
#define HFI1_MSG_SYS_SESSION_INIT 0x20006U
#define HFI1_MSG_SYS_SESSION_END 0x20007U
#define HFI1_MSG_SYS_IDLE 0x20008U
#define HFI1_MSG_SYS_COV 0x20009U
#define HFI1_MSG_SYS_PROPERTY_INFO 0x2000aU
#define HFI1_MSG_EVENT_NOTIFY 0x21001U
#define HFI1_MSG_SESSION_GET_SEQUENCE_HEADER 0x21002U
#define HFI1_MSG_SYS_PING_ACK 0x220002U
#define HFI1_MSG_SYS_SESSION_ABORT 0x220004U
#define HFI1_MSG_SESSION_LOAD_RESOURCES 0x221001U
#define HFI1_MSG_SESSION_START 0x221002U
#define HFI1_MSG_SESSION_STOP 0x221003U
#define HFI1_MSG_SESSION_SUSPEND 0x221004U
#define HFI1_MSG_SESSION_RESUME 0x221005U
#define HFI1_MSG_SESSION_FLUSH 0x221006U
#define HFI1_MSG_SESSION_EMPTY_BUFFER 0x221007U
#define HFI1_MSG_SESSION_FILL_BUFFER 0x221008U
#define HFI1_MSG_SESSION_PROPERTY_INFO 0x221009U
#define HFI1_MSG_SESSION_RELEASE_RESOURCES 0x22100aU
#define HFI1_MSG_SESSION_PARSE_SEQUENCE_HEADER 0x22100bU
#define HFI1_MSG_SESSION_RELEASE_BUFFERS 0x22100cU

/* System properties. */
#define HFI1_PROPERTY_SYS_DEBUG_CONFIG 0x1U
#define HFI1_PROPERTY_SYS_IDLE_INDICATOR 0x4U
#define HFI1_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL 0x5U
#define HFI1_PROPERTY_SYS_IMAGE_VERSION 0x6U
/* Session properties (HFI 4xx layouts). */
#define HFI1_PROPERTY_PARAM_FRAME_SIZE 0x1001U
#define HFI1_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT 0x1003U
#define HFI1_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SUPPORTED 0x1004U
#define HFI1_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT 0x1005U
#define HFI1_PROPERTY_PARAM_PROFILE_LEVEL_SUPPORTED 0x1006U
#define HFI1_PROPERTY_PARAM_CAPABILITY_SUPPORTED 0x1007U
#define HFI1_PROPERTY_PARAM_CODEC_SUPPORTED 0x1009U
#define HFI1_PROPERTY_PARAM_CODEC_MASK_SUPPORTED 0x100eU
#define HFI1_PROPERTY_PARAM_MAX_SESSIONS_SUPPORTED 0x1010U
#define HFI1_PROPERTY_PARAM_WORK_MODE 0x1015U
#define HFI1_PROPERTY_PARAM_WORK_ROUTE 0x1017U
#define HFI1_PROPERTY_CONFIG_FRAME_RATE 0x2001U
#define HFI1_PROPERTY_CONFIG_VIDEOCORES_USAGE 0x2002U
#define HFI1_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL 0x201001U
#define HFI1_PROPERTY_PARAM_BUFFER_ALLOC_MODE_SUPPORTED 0x20100bU
#define HFI1_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL 0x20100cU
#define HFI1_PROPERTY_CONFIG_BUFFER_REQUIREMENTS 0x202001U
#define HFI1_PROPERTY_PARAM_VDEC_MULTI_STREAM 0x1003001U
#define HFI1_PROPERTY_PARAM_VDEC_CONCEAL_COLOR 0x1003002U
#define HFI1_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH 0x1003007U
#define HFI1_PROPERTY_PARAM_VDEC_PIC_STRUCT 0x1003009U
#define HFI1_PROPERTY_PARAM_VDEC_COLOUR_SPACE 0x100300aU
#define HFI1_PROPERTY_PARAM_VDEC_ENABLE_SUFFICIENT_SEQCHANGE_EVENT 0x100300bU
#define HFI1_PROPERTY_PARAM_VDEC_CONTINUE_DATA_TRANSFER 0x1203001U
#define HFI1_PROPERTY_PARAM_VDEC_OUTPUT_ORDER 0x1203005U
#define HFI1_PROPERTY_PARAM_VDEC_DPB_COUNTS 0x120300eU
#define HFI1_PROPERTY_CONFIG_VDEC_ENTROPY 0x1204004U
#define HFI1_INDEX_EXTRADATA_INPUT_CROP 0x0700000eU
#define HFI1_PROPERTY_PARAM_VENC_RATE_CONTROL 0x2005004U
#define HFI1_PROPERTY_PARAM_VENC_SESSION_QP_RANGE_V2 0x2005009U
#define HFI1_PROPERTY_PARAM_VENC_LTRMODE 0x200501cU
#define HFI1_PROPERTY_PARAM_VENC_H264_VUI_TIMING_INFO 0x200501eU
#define HFI1_PROPERTY_PARAM_VENC_INITIAL_QP 0x2005028U
#define HFI1_PROPERTY_CONFIG_VENC_TARGET_BITRATE 0x2006001U
#define HFI1_PROPERTY_CONFIG_VENC_IDR_PERIOD 0x2006002U
#define HFI1_PROPERTY_CONFIG_VENC_INTRA_PERIOD 0x2006003U
#define HFI1_PROPERTY_CONFIG_VENC_REQUEST_SYNC_FRAME 0x2006004U
#define HFI1_PROPERTY_CONFIG_VENC_SYNC_FRAME_SEQUENCE_HEADER 0x2006008U
#define HFI1_PROPERTY_CONFIG_VENC_MARKLTRFRAME 0x2006009U
#define HFI1_PROPERTY_CONFIG_VENC_USELTRFRAME 0x200600aU
#define HFI1_LTR_MODE_MANUAL 0x1U

#define HFI1_ARCH_OX 0x1U
#define HFI1_DOMAIN_ENCODER 1U
#define HFI1_DOMAIN_DECODER 2U
#define HFI1_CODEC_H264 0x2U
#define HFI1_CODEC_MPEG2 0x10U
#define HFI1_CODEC_VP8 0x1000U
#define HFI1_CODEC_HEVC 0x2000U
#define HFI1_CODEC_VP9 0x4000U
#define HFI1_COLOR_FORMAT_NV12 0x2U
#define HFI1_COLOR_FORMAT_P010 0x4003U
#define HFI1_COLOR_FORMAT_NV12_UBWC 0x8002U
#define HFI1_COLOR_FORMAT_YUV420_TP10_UBWC 0xc002U
#define HFI1_BITDEPTH_8 0x0U
#define HFI1_BITDEPTH_10 0x2U
/* FILL_BUFFER done picture types. */
#define HFI1_PICTURE_I 0x1U
#define HFI1_PICTURE_P 0x2U
#define HFI1_PICTURE_B 0x4U
#define HFI1_PICTURE_IDR 0x8U
#define HFI1_OUTPUT_ORDER_DISPLAY 0x1000001U
#define HFI1_OUTPUT_ORDER_DECODE 0x1000002U
#define HFI1_RATE_CONTROL_OFF 0x1000001U
#define HFI1_RATE_CONTROL_VBR_CFR 0x1000003U
#define HFI1_RATE_CONTROL_CBR_CFR 0x1000005U
#define HFI1_RATE_CONTROL_CQ 0x1000008U
#define HFI1_DEBUG_MSG_ERROR 0x08U
#define HFI1_DEBUG_MSG_FATAL 0x10U
#define HFI1_DEBUG_MODE_QUEUE 0x01U
#define HFI1_FLUSH_ALL 0x1000004U

/* Buffer types (HFI 4xx). */
#define HFI1_BUFFER_INPUT 0x1U
#define HFI1_BUFFER_OUTPUT 0x2U
#define HFI1_BUFFER_OUTPUT2 0x3U
#define HFI1_BUFFER_INTERNAL_PERSIST 0x4U
#define HFI1_BUFFER_INTERNAL_PERSIST_1 0x5U
#define HFI1_BUFFER_INTERNAL_SCRATCH 0x6U
#define HFI1_BUFFER_INTERNAL_SCRATCH_1 0x7U
#define HFI1_BUFFER_INTERNAL_SCRATCH_2 0x8U
/* Buffer flags. */
#define HFI1_BUFFERFLAG_EOS 0x1U
#define HFI1_BUFFERFLAG_DATACORRUPT 0x8U
#define HFI1_BUFFERFLAG_CODECCONFIG 0x80U
#define HFI1_BUFFERFLAG_READONLY 0x200U

/* Errors carried by answers and events. */
#define HFI1_ERR_NONE 0x0U
#define HFI1_ERR_SYS_FATAL 0x1U
#define HFI1_ERR_SESSION_FATAL 0x1001U
#define HFI1_ERR_SESSION_UNSUPPORTED_SETTING 0x1008U
#define HFI1_ERR_SESSION_ENC_OVERFLOW 0x100cU
#define HFI1_ERR_SESSION_UNSUPPORT_BUFFERTYPE 0x1010U
#define HFI1_ERR_SESSION_INVALID_SCALE_FACTOR 0x1012U
#define HFI1_ERR_SESSION_UPSCALE_NOT_SUPPORTED 0x1013U
/* EVENT_NOTIFY ids. */
#define HFI1_EVENT_SYS_ERROR 0x1U
#define HFI1_EVENT_SESSION_ERROR 0x2U
#define HFI1_EVENT_DATA_SEQUENCE_CHANGED_SUFFICIENT 0x1000001U
#define HFI1_EVENT_DATA_SEQUENCE_CHANGED_INSUFFICIENT 0x1000002U
#define HFI1_EVENT_SEQUENCE_CHANGED 0x1000003U
#define HFI1_EVENT_PROPERTY_CHANGED 0x1000004U
#define HFI1_EVENT_RELEASE_BUFFER_REFERENCE 0x1000006U

typedef struct hfi1_pkt_hdr{
	uint32_t size;		/* bytes, including this header */
	uint32_t type;
}hfi1_pkt_hdr;

typedef struct hfi1_session_hdr{
	uint32_t size;
	uint32_t type;
	uint32_t session_id;
}hfi1_session_hdr;

typedef struct hfi1_event{
	hfi1_session_hdr shdr;
	uint32_t event_id;
	uint32_t data1,data2;
	/* then event data words */
}hfi1_event;

/* A debug queue packet: this header, then text. */
typedef struct hfi1_debug_hdr{
	hfi1_pkt_hdr hdr;
	uint32_t msg_type,msg_size,time_hi,time_lo;
}hfi1_debug_hdr;

_Static_assert(sizeof(hfi1_pkt_hdr)==8,"gen1 packet header");
_Static_assert(sizeof(hfi1_session_hdr)==12,"gen1 session header");
_Static_assert(sizeof(hfi1_event)==24,"gen1 event");
_Static_assert(sizeof(hfi1_debug_hdr)==24,"gen1 debug header");

/* A buffer for EMPTY_BUFFER, FILL_BUFFER, SET_BUFFERS and RELEASE_BUFFERS. */
typedef struct hfi1_frame{
	uint32_t buffer_type;		/* HFI1_BUFFER_* */
	uint32_t addr;			/* device address */
	uint32_t alloc_len,filled_len,offset;
	uint32_t flags;			/* HFI1_BUFFERFLAG_* */
	uint32_t tag;			/* input or output tag */
	uint64_t timestamp;		/* microseconds */
}hfi1_frame;

/* What sys init done says about the firmware; only what was there is set. */
typedef struct hfi1_caps{
	uint32_t dec_codecs,enc_codecs;	/* HFI1_CODEC_* masks */
	uint32_t max_sessions;
	uint32_t profile_levels,capabilities;
}hfi1_caps;

/*
 * Command messages; each returns 0, EINVAL for bad arguments or ENOSPC when
 * cap is too small (nothing written then). Session commands take the session
 * id first.
 */
extern int hfi1_cmd_sys_init(void*buf,size_t cap);
extern int hfi1_cmd_sys_pc_prep(void*buf,size_t cap);
/* SYS_SET_PROPERTY or SESSION_SET_PROPERTY (session_id!=0) of n words. */
extern int hfi1_cmd_property(void*buf,size_t cap,uint32_t session_id,uint32_t prop,const uint32_t*value,unsigned n);
extern int hfi1_cmd_get_property(void*buf,size_t cap,uint32_t session_id,uint32_t prop);
extern int hfi1_cmd_session_init(void*buf,size_t cap,uint32_t session_id,uint32_t domain,uint32_t codec);
/* SESSION_END, LOAD_RESOURCES, START, STOP, RELEASE_RESOURCES, CONTINUE. */
extern int hfi1_cmd_session(void*buf,size_t cap,uint32_t session_id,uint32_t type);
extern int hfi1_cmd_flush(void*buf,size_t cap,uint32_t session_id,uint32_t flush_type);
/* EMPTY_BUFFER: compressed for a decoder's input, plane 0 for an encoder's. */
extern int hfi1_cmd_empty_buffer(void*buf,size_t cap,uint32_t session_id,bool encoder,const hfi1_frame*f);
extern int hfi1_cmd_fill_buffer(void*buf,size_t cap,uint32_t session_id,const hfi1_frame*f);
/* SET_BUFFERS, or RELEASE_BUFFERS asking for an answer. */
extern int hfi1_cmd_buffers(void*buf,size_t cap,uint32_t session_id,bool release,const hfi1_frame*f);
/* The message that answers a command; 0 when it is not answered. */
extern uint32_t hfi1_answer(uint32_t cmd);

/*
 * A received gen1 message is well formed: the size word is the size read,
 * covers the fixed part of its type, and a session message has its id.
 * Unknown types only need a header.
 */
extern int hfi1_check_msg(const void*pkt,size_t bytes);
/* The same for a command, as the firmware would take it. */
extern int hfi1_check_cmd(const void*pkt,size_t bytes);
/* Whether a checked message type carries a session header. */
extern bool hfi1_msg_has_session(uint32_t type);
/* The error word of an answer; 0 when its type has none. */
extern uint32_t hfi1_msg_error(const void*pkt,size_t bytes);
/*
 * The property words of a sys init done (after num_properties). Reads stay
 * inside bytes; EPROTO when an entry runs past them.
 */
extern int hfi1_parse_caps(const void*data,size_t bytes,hfi1_caps*caps);

#endif
