/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MEDIA_CAMERA_WIRE_H
#define _KERNEL_MEDIA_CAMERA_WIRE_H

#include<stddef.h>
#include<stdint.h>

/* All multibyte fields are little endian. Counter accesses are atomic u32. */
#define CAMERA_ABI 1
#define CAMERA_MAGIC 0x4d414341U
#define CAMERA_HDR_SIZE 256
#define CAMERA_SQE_SIZE 64
#define CAMERA_CQE_SIZE 32
#define CAMERA_MAX_STREAMS 8
#define CAMERA_NO_SLOT 0xffffU
#define CAMERA_NO_META UINT32_MAX
#define CAMERA_PARAM_BYTES (256U*1024)
#define CAMERA_MAX_PARAM (64U*1024)
#define CAMERA_META_STRIDE 4096
#define CAMERA_EVENT_RESERVE 8

enum camera_region_id{
	CAMERA_HDR, CAMERA_CLIENT, CAMERA_SQ, CAMERA_CQ, CAMERA_PARAM,
	CAMERA_META, CAMERA_REGION_COUNT,
};

enum camera_opcode{CAMERA_NOP=0, CAMERA_CAPTURE=0x20};
enum camera_cqe_kind{
	CAMERA_FRAME=1, CAMERA_DONE=2, CAMERA_EVENT=4, CAMERA_REJECT=8,
};
enum camera_ring_flag{
	CAMERA_RUNNING=1, CAMERA_PAUSED=2, CAMERA_FAILED=4,
	CAMERA_CLOSING=8, CAMERA_HUP=16,
};
enum camera_tlv_type{
	CAMERA_REQUEST=0x8001, CAMERA_SETTINGS=0x8002, CAMERA_RESULT=0x8003,
	CAMERA_FRAME_META=0x8004, CAMERA_EVENT_META=0x8005,
	CAMERA_REJECT_META=0x8006, CAMERA_IPA=0x8007,
};

typedef struct camera_header{
	uint32_t magic,abi,hdr_size,sqe_size,cqe_size,sq_entries,cq_entries,features;
	uint64_t gen;
	uint32_t sq_head,cq_tail,flags,reserved;
	uint64_t state_seq,event_seq;
	uint8_t pad[184];
}camera_header;

typedef struct camera_client{uint32_t sq_tail,cq_head;}camera_client;

typedef struct camera_sqe{
	uint8_t opcode,flags;
	uint16_t nr_slots;
	uint32_t reserved;
	uint64_t request_id,deadline_ns;
	uint32_t param_off,param_len,gen_lo,max_queue_frames;
	uint16_t slots[CAMERA_MAX_STREAMS];
	uint32_t gen_hi,reserved_end;
}camera_sqe;

typedef struct camera_cqe{
	uint64_t request_id;
	int32_t status;
	uint32_t flags;
	uint64_t sof_or_event;
	uint16_t slot,stream;
	uint32_t meta_off;
}camera_cqe;

typedef struct camera_tlv{uint16_t type,version;uint32_t size;}camera_tlv;
typedef struct camera_target{
	uint16_t stream,slot;
	uint32_t reserved;
	uint64_t cookie;
}camera_target;

_Static_assert(sizeof(camera_header)==CAMERA_HDR_SIZE,"camera header size");
_Static_assert(offsetof(camera_header,gen)==32,"camera generation offset");
_Static_assert(offsetof(camera_header,sq_head)==40,"camera counter offset");
_Static_assert(offsetof(camera_header,state_seq)==56,"camera revision offset");
_Static_assert(sizeof(camera_sqe)==CAMERA_SQE_SIZE,"camera SQE size");
_Static_assert(offsetof(camera_sqe,request_id)==8,"camera request offset");
_Static_assert(offsetof(camera_sqe,param_off)==24,"camera param offset");
_Static_assert(offsetof(camera_sqe,slots)==40,"camera slots offset");
_Static_assert(offsetof(camera_sqe,gen_hi)==56,"camera generation high offset");
_Static_assert(sizeof(camera_cqe)==CAMERA_CQE_SIZE,"camera CQE size");
_Static_assert(offsetof(camera_cqe,sof_or_event)==16,"camera timestamp offset");
_Static_assert(offsetof(camera_cqe,meta_off)==28,"camera metadata offset");
_Static_assert(sizeof(camera_tlv)==8&&sizeof(camera_target)==16,"camera TLV sizes");

#endif
