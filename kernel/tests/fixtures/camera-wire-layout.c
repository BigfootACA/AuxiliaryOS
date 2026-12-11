/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/media/camera-wire.h>

/* The runner reads the emitted section without executing target code. */
static const struct{
	camera_header header;
	camera_client client;
	camera_sqe sqe;
	camera_cqe cqe;
	camera_tlv tlv;
	camera_target target;
}wire __attribute__((used,section(".camera_wire")))={
	.header={
		.magic=CAMERA_MAGIC,.abi=CAMERA_ABI,.hdr_size=CAMERA_HDR_SIZE,
		.sqe_size=CAMERA_SQE_SIZE,.cqe_size=CAMERA_CQE_SIZE,.sq_entries=16,
		.cq_entries=32,.gen=0x102030405060708ULL,.sq_head=0xffffffffU,
		.cq_tail=1,.flags=CAMERA_RUNNING,.state_seq=2,.event_seq=1,
	},
	.client={.sq_tail=1,.cq_head=0xffffffffU},
	.sqe={
		.opcode=CAMERA_CAPTURE,.nr_slots=1,.request_id=0x0102030405060708ULL,
		.deadline_ns=0x1011121314151617ULL,.param_off=8,.param_len=32,
		.gen_lo=0x05060708,.max_queue_frames=8,.gen_hi=0x01020304,
		.slots={3,0xffff,0xffff,0xffff,0xffff,0xffff,0xffff,0xffff},
	},
	.cqe={
		.request_id=0x0102030405060708ULL,.status=-5,.flags=CAMERA_FRAME,
		.sof_or_event=0x2122232425262728ULL,.slot=3,.stream=7,.meta_off=0x1000,
	},
	.tlv={.type=CAMERA_REQUEST,.version=1,.size=32},
	.target={.stream=7,.slot=3,.cookie=0x3132333435363738ULL},
};
