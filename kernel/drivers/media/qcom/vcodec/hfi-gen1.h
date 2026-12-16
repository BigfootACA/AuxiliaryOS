/* SPDX-License-Identifier: GPL-2.0-only */
/* Venus HFI (gen1) wire format: identifiers and fixed structures only. */
#ifndef QCOM_VCODEC_HFI_GEN1_H
#define QCOM_VCODEC_HFI_GEN1_H

#include<stdint.h>

/* System commands; a message carries the command id plus HFI1_MSG_OFFSET. */
#define HFI1_CMD_SYS_INIT 0x10001U
#define HFI1_CMD_SYS_PC_PREP 0x10002U
#define HFI1_CMD_SYS_SET_RESOURCE 0x10003U
#define HFI1_CMD_SYS_SET_PROPERTY 0x10005U
#define HFI1_CMD_SYS_GET_PROPERTY 0x10006U
#define HFI1_CMD_SYS_SESSION_INIT 0x10007U
#define HFI1_CMD_SYS_SESSION_END 0x10008U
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
#define HFI1_MSG_OFFSET 0x10000U
#define HFI1_MSG_EVENT_NOTIFY 0x21001U

#define HFI1_PROPERTY_SYS_IMAGE_VERSION 6U

/* Internal buffer types (HFI 4xx). */
#define HFI1_BUFFER_INTERNAL_PERSIST 0x4U
#define HFI1_BUFFER_INTERNAL_PERSIST_1 0x5U
#define HFI1_BUFFER_INTERNAL_SCRATCH 0x6U
#define HFI1_BUFFER_INTERNAL_SCRATCH_1 0x7U
#define HFI1_BUFFER_INTERNAL_SCRATCH_2 0x8U

typedef struct hfi1_pkt_hdr{
	uint32_t size;		/* bytes, including this header */
	uint32_t type;
}hfi1_pkt_hdr;

typedef struct hfi1_session_hdr{
	uint32_t size;
	uint32_t type;
	uint32_t session_id;
}hfi1_session_hdr;

_Static_assert(sizeof(hfi1_pkt_hdr)==8,"gen1 packet header");
_Static_assert(sizeof(hfi1_session_hdr)==12,"gen1 session header");

/* A received gen1 message is well formed: size matches and covers its header. */
extern int hfi1_check_msg(const void*pkt,size_t bytes);

#endif
