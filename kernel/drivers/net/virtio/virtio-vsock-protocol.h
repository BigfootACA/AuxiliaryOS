/* SPDX-License-Identifier: BSD-3-Clause */

#ifndef KERNEL_VIRTIO_VSOCK_PROTOCOL_H
#define KERNEL_VIRTIO_VSOCK_PROTOCOL_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

#define VIRTIO_ID_VSOCK 19U
#define VIRTIO_VSOCK_F_SEQPACKET 1U
#define VIRTIO_VSOCK_MAX_PKT_BUF_SIZE (64U*1024U)

typedef struct virtio_vsock_config{
	uint64_t guest_cid;
}cdecl_attr_packed virtio_vsock_config;

typedef struct virtio_vsock_event{
	uint32_t id;
}cdecl_attr_packed virtio_vsock_event;

#define VIRTIO_VSOCK_EVENT_TRANSPORT_RESET 0U

typedef struct virtio_vsock_hdr{
	uint64_t src_cid;
	uint64_t dst_cid;
	uint32_t src_port;
	uint32_t dst_port;
	uint32_t length;
	uint16_t type;
	uint16_t op;
	uint32_t flags;
	uint32_t buf_alloc;
	uint32_t fwd_cnt;
}cdecl_attr_packed virtio_vsock_hdr;

#define VIRTIO_VSOCK_TYPE_STREAM 1U
#define VIRTIO_VSOCK_TYPE_SEQPACKET 2U

#define VIRTIO_VSOCK_OP_INVALID 0U
#define VIRTIO_VSOCK_OP_REQUEST 1U
#define VIRTIO_VSOCK_OP_RESPONSE 2U
#define VIRTIO_VSOCK_OP_RST 3U
#define VIRTIO_VSOCK_OP_SHUTDOWN 4U
#define VIRTIO_VSOCK_OP_RW 5U
#define VIRTIO_VSOCK_OP_CREDIT_UPDATE 6U
#define VIRTIO_VSOCK_OP_CREDIT_REQUEST 7U

#define VIRTIO_VSOCK_SHUTDOWN_RCV 1U
#define VIRTIO_VSOCK_SHUTDOWN_SEND 2U
#define VIRTIO_VSOCK_SEQ_EOM 1U
#define VIRTIO_VSOCK_SEQ_EOR 2U

extern int virtio_vsock_reply_reset_required(uint16_t op,int result);
extern bool virtio_vsock_tx_defer_required(uint16_t op,int result);
extern bool virtio_vsock_tx_retry_retains(int result);
extern bool virtio_vsock_header_matches(
	const virtio_vsock_hdr*header,uint64_t src_cid,uint32_t src_port,
	uint64_t dst_cid,uint32_t dst_port,uint16_t type
);

static_assert(sizeof(virtio_vsock_config)==8,"VirtIO vsock config mismatch");
static_assert(sizeof(virtio_vsock_event)==4,"VirtIO vsock event mismatch");
static_assert(sizeof(virtio_vsock_hdr)==44,"VirtIO vsock header mismatch");
static_assert(offsetof(virtio_vsock_hdr,src_cid)==0,"VirtIO vsock src CID offset mismatch");
static_assert(offsetof(virtio_vsock_hdr,dst_cid)==8,"VirtIO vsock dst CID offset mismatch");
static_assert(offsetof(virtio_vsock_hdr,length)==24,"VirtIO vsock length offset mismatch");
static_assert(offsetof(virtio_vsock_hdr,buf_alloc)==36,"VirtIO vsock credit offset mismatch");

#endif
