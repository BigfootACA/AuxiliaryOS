/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO vsock wire-format self test.
 */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<vm_sockets.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/net/vsock.h>
#include<kernel/virtio/virtio-internal.h>
#include"../../drivers/net/virtio/virtio-vsock-protocol.h"

static int virtio_vsock_selftest(void){
	virtio_vsock_hdr connection={
		.src_cid=virtio_cpu_to_le64(3U),
		.dst_cid=virtio_cpu_to_le64(42U),
		.src_port=virtio_cpu_to_le32(5000U),
		.dst_port=virtio_cpu_to_le32(6000U),
		.type=virtio_cpu_to_le16(VIRTIO_VSOCK_TYPE_STREAM),
	};
	int failed=0;
#define check(_condition,_message) do{ \
	if(!(_condition)){ \
		failed++; \
		log_error("virtio-vsock selftest: %s",(_message)); \
	} \
}while(0)
	check(
		sizeof(virtio_vsock_config)==8&&
		offsetof(virtio_vsock_config,guest_cid)==0,
		"configuration ABI"
	);
	check(
		sizeof(virtio_vsock_hdr)==44&&
		offsetof(virtio_vsock_hdr,src_port)==16&&
		offsetof(virtio_vsock_hdr,dst_port)==20&&
		offsetof(virtio_vsock_hdr,type)==28&&
		offsetof(virtio_vsock_hdr,op)==30,
		"packet header ABI"
	);
	check(
		VIRTIO_VSOCK_MAX_PKT_BUF_SIZE==64U*1024U&&
		VIRTIO_VSOCK_MAX_PKT_BUF_SIZE+sizeof(virtio_vsock_hdr)==65580U,
		"maximum packet payload size"
	);
	check(
		VIRTIO_ID_VSOCK==19U&&
		VIRTIO_VSOCK_TYPE_STREAM==1U&&
		VIRTIO_VSOCK_TYPE_SEQPACKET==2U&&
		VIRTIO_VSOCK_OP_REQUEST==1U&&
		VIRTIO_VSOCK_OP_RESPONSE==2U&&
		VIRTIO_VSOCK_OP_RST==3U&&
		VIRTIO_VSOCK_OP_SHUTDOWN==4U&&
		VIRTIO_VSOCK_OP_RW==5U,
		"protocol identifiers"
	);
	check(
		VIRTIO_VSOCK_OP_CREDIT_UPDATE==6U&&
		VIRTIO_VSOCK_OP_CREDIT_REQUEST==7U,
		"credit operation identifiers"
	);
	check(
		VIRTIO_VSOCK_SHUTDOWN_RCV==1U&&
		VIRTIO_VSOCK_SHUTDOWN_SEND==2U&&
		VIRTIO_VSOCK_SEQ_EOM==1U&&
		VIRTIO_VSOCK_SEQ_EOR==2U&&
		VSOCK_TRANSPORT_SEQ_EOM==VIRTIO_VSOCK_SEQ_EOM&&
		VSOCK_TRANSPORT_SEQ_EOR==VIRTIO_VSOCK_SEQ_EOR,
		"operation flags"
	);
	check(
		sizeof(virtio_vsock_event)==4U&&
		VIRTIO_VSOCK_EVENT_TRANSPORT_RESET==0U,
		"transport reset event ABI"
	);
	check(
		!virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RST,ENOENT)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,ENOENT)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,EPROTO)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,EPROTOTYPE)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_REQUEST,EAGAIN)&&
		virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,ENOBUFS)&&
		!virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_CREDIT_REQUEST,EAGAIN)&&
		!virtio_vsock_reply_reset_required(VIRTIO_VSOCK_OP_RW,0),
		"reset reply policy"
	);
	check(
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_REQUEST,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_RESPONSE,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_RST,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_SHUTDOWN,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_CREDIT_UPDATE,ENOSPC)&&
		virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_CREDIT_REQUEST,ENOSPC)&&
		!virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_RW,ENOSPC)&&
		!virtio_vsock_tx_defer_required(VIRTIO_VSOCK_OP_RST,EFAULT),
		"control frame retry policy"
	);
	check(
		virtio_vsock_tx_retry_retains(ENOSPC)&&
		virtio_vsock_tx_retry_retains(EFAULT)&&
		!virtio_vsock_tx_retry_retains(0),
		"queued control retry ownership"
	);
	check(
		virtio_vsock_header_matches(
			&connection,3U,5000U,42U,6000U,VIRTIO_VSOCK_TYPE_STREAM
		)&&!virtio_vsock_header_matches(
			&connection,3U,5000U,42U,6001U,VIRTIO_VSOCK_TYPE_STREAM
		)&&!virtio_vsock_header_matches(
			&connection,3U,5000U,42U,6000U,VIRTIO_VSOCK_TYPE_SEQPACKET
		),
		"queued connection frame matching"
	);
	check(
		sizeof(sockaddr_vm)==sizeof(struct sockaddr)&&
		offsetof(sockaddr_vm,svm_port)==4&&
		offsetof(sockaddr_vm,svm_cid)==8&&
		offsetof(sockaddr_vm,svm_flags)==12,
		"userspace address ABI"
	);
#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	virtio_vsock,"virtio-vsock","VirtIO vsock wire-format self test",
	virtio_vsock_selftest,SELFTEST_DEFAULT
);
