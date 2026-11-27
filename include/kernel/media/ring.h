/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native media job ring ABI. The owner mmaps the ring file once and
 * submits work through a shared submission queue; completion events
 * come back on a completion queue the same mapping shows. Every
 * structure is little endian and naturally aligned.
 */
#ifndef _KERNEL_MEDIA_RING_H
#define _KERNEL_MEDIA_RING_H

#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define AUX_MEDIA_ABI_VERSION 1
#define AUX_MEDIA_RING_MAGIC 0x31524d41U

#define AUX_MEDIA_HDR_SIZE 256
#define AUX_MEDIA_SQE_SIZE 64
#define AUX_MEDIA_CQE_SIZE 32

#define AUX_MEDIA_SQ_ENTRIES_DEFAULT 64
#define AUX_MEDIA_CQ_ENTRIES_DEFAULT 256
#define AUX_MEDIA_PARAM_SIZE_DEFAULT (256*1024)
#define AUX_MEDIA_META_SIZE_DEFAULT (64*1024)
#define AUX_MEDIA_RING_MAX_SIZE (64ULL*1024U*1024U)
#define AUX_MEDIA_FENCE_SLOTS 16
/* int32 fd, written before the CQE that carries the same fd in aux32. */
#define AUX_MEDIA_FENCE_OFFSET(seq) (((seq)%AUX_MEDIA_FENCE_SLOTS)*sizeof(int32_t))

/* The kernel keeps this many completion slots for its own events. */
#define AUX_MEDIA_RING_RESERVED_EVENTS 8
#define AUX_MEDIA_SQE_MAX_SLOTS 8
#define AUX_MEDIA_PARAM_MAX (64*1024)
#define AUX_MEDIA_SLOT_NONE 0xffffU
#define AUX_MEDIA_BITSTREAM_SLOTS 64
#define AUX_MEDIA_FRAME_SLOTS 64
#define AUX_MEDIA_SLOT_MAX (AUX_MEDIA_BITSTREAM_SLOTS+AUX_MEDIA_FRAME_SLOTS)

#define AUX_MEDIA_OP_NOP 0
#define AUX_MEDIA_OP_DECODE 1
#define AUX_MEDIA_OP_GIVE_FRAME 2
#define AUX_MEDIA_OP_ENCODE 3
#define AUX_MEDIA_OP_GIVE_BITSTREAM 4
#define AUX_MEDIA_OP_DRAIN 5
#define AUX_MEDIA_OP_CAPTURE 6
#define AUX_MEDIA_OP_SET_PARAMS 7

#define AUX_SQE_IN_FENCE 0x01U
#define AUX_SQE_OUT_FENCE 0x02U
#define AUX_SQE_LINK_PRESENT 0x04U
#define AUX_SQE_CONTINUE 0x08U
#define AUX_SQE_EOS 0x10U
#define AUX_SQE_KEYFRAME 0x20U
#define AUX_SQE_DISCARD 0x40U

#define AUX_CQE_FRAME 0x01U
#define AUX_CQE_EOS 0x02U
#define AUX_CQE_EVENT 0x04U
#define AUX_CQE_ERROR_CONCEALED 0x08U
#define AUX_CQE_KEYFRAME 0x10U
#define AUX_CQE_OUT_FENCE 0x20U
#define AUX_CQE_SLOT_RELEASED 0x40U
#define AUX_CQE_REQUEST_DONE 0x80U

#define AUX_RING_FAILED 0x01U
#define AUX_RING_RECONFIG 0x02U
#define AUX_RING_SUSPENDED 0x04U

#define AUX_MEDIA_EVENT_SOURCE_CHANGE 1
#define AUX_MEDIA_EVENT_EOS 2
#define AUX_MEDIA_EVENT_ERROR 3
#define AUX_MEDIA_EVENT_SUSPENDED 4
#define AUX_MEDIA_EVENT_RESUMED 5
#define AUX_MEDIA_EVENT_SKIPPED 6
#define AUX_MEDIA_EVENT_FRAME_DROPPED 7

/* EVENT CQEs carry the code in pts_or_event, and a small payload in aux16. */
#define AUX_MEDIA_EVENT_VALUE(code,payload) \
	(((uint64_t)(code)<<32)|(uint32_t)(payload))
#define AUX_MEDIA_EVENT_CODE(value) ((uint32_t)((value)>>32))
#define AUX_MEDIA_EVENT_PAYLOAD(value) ((uint32_t)(value))

typedef struct aux_media_ring_hdr{
	/* cache line 0: identity and geometry */
	uint32_t magic,abi_version,hdr_size,sqe_size,cqe_size;
	uint32_t sq_entries,cq_entries;
	uint32_t features;
	uint32_t pad0[5];
	/* arena geometry */
	uint64_t param_offset,param_size,meta_offset,meta_size;
	/* cache line 1: the owner writes these with release stores */
	uint32_t sq_tail,cq_head;
	uint32_t pad1[14];
	/* cache line 2: the kernel writes these with release stores */
	uint32_t sq_head,cq_tail;
	uint32_t flags,dropped_events;
	uint64_t completed_seq;
	uint64_t generation;
	uint32_t pad2[8];
}aux_media_ring_hdr;

typedef struct aux_media_sqe{
	uint8_t opcode;
	uint8_t flags;
	uint16_t nr_slots;
	int32_t in_fence_fd;
	uint64_t user_data;
	uint64_t pts;
	uint32_t param_offset;
	uint32_t param_size;
	uint32_t generation;
	uint32_t bytes;
	uint16_t slots[AUX_MEDIA_SQE_MAX_SLOTS];
	uint32_t pad[2];
}aux_media_sqe;

typedef struct aux_media_cqe{
	uint64_t user_data;
	int32_t result;
	uint32_t flags;
	uint64_t pts_or_event;
	uint16_t slot;
	uint16_t aux16;
	uint32_t aux32;
}aux_media_cqe;

_Static_assert(sizeof(aux_media_ring_hdr)<=AUX_MEDIA_HDR_SIZE,
	"aux_media_ring_hdr must fit the reserved header area");
_Static_assert(sizeof(aux_media_sqe)==AUX_MEDIA_SQE_SIZE,
	"aux_media_sqe must stay 64 bytes");
_Static_assert(sizeof(aux_media_cqe)==AUX_MEDIA_CQE_SIZE,
	"aux_media_cqe must stay 32 bytes");

#ifdef __cplusplus
}
#endif
#endif
