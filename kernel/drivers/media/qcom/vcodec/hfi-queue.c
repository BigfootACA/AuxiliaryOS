// SPDX-License-Identifier: GPL-2.0-only
#include<defines.h>
#include<errno.h>
#include<string.h>
#include"hfi-queue.h"

const vcodec_queue_layout vcodec_queue_layout_gen1={
	.table_header=6*sizeof(uint32_t),
	.queue_bytes=800U*1024U,
	.doorbell_on_rx_req=true,
};

/* version..num_active_q, an 8-byte device address and a 256-byte name. */
const vcodec_queue_layout vcodec_queue_layout_gen2={
	.table_header=6*sizeof(uint32_t)+sizeof(uint64_t)+256,
	.queue_bytes=1024U*1024U,
	.doorbell_on_rx_req=false,
};

static size_t rings_offset(const vcodec_queue_layout*layout){
	return round_up(layout->table_header+VCODEC_QUEUES*sizeof(vcodec_qhdr),64);
}

size_t vcodec_queue_mem_size(const vcodec_queue_layout*layout){
	if(!layout)return 0;
	return round_up(rings_offset(layout)+(size_t)VCODEC_QUEUES*layout->queue_bytes,4096);
}

int vcodec_queue_init(const vcodec_queue_layout*layout,void*mem,size_t mem_size,
	uint64_t iova,vcodec_queue q[VCODEC_QUEUES]){
	uint32_t*table=mem;
	size_t rings;
	if(!layout||!mem||!q||mem_size<vcodec_queue_mem_size(layout)||layout->queue_bytes%4)return EINVAL;
	rings=rings_offset(layout);
	if(iova+mem_size-1>UINT32_MAX)return ERANGE;
	memset(mem,0,mem_size);
	table[0]=0;						/* version */
	table[1]=(uint32_t)(layout->table_header+VCODEC_QUEUES*sizeof(vcodec_qhdr));
	table[2]=(uint32_t)layout->table_header;		/* first queue header */
	table[3]=sizeof(vcodec_qhdr);
	table[4]=VCODEC_QUEUES;
	table[5]=VCODEC_QUEUES;
	for(unsigned i=0;i<VCODEC_QUEUES;i++){
		vcodec_qhdr*hdr=(vcodec_qhdr*)((uint8_t*)mem+layout->table_header+i*sizeof(vcodec_qhdr));
		size_t ring=rings+(size_t)i*layout->queue_bytes;
		hdr->status=1;
		hdr->start_addr=(uint32_t)(iova+ring);
		hdr->type=i|(VCODEC_QHDR_TYPE_V1<<16);
		hdr->q_size=layout->queue_bytes/4;
		/* The host reads messages and wants an interrupt for them. */
		hdr->rx_req=i==VCODEC_QUEUE_MSG;
		q[i]=(vcodec_queue){.hdr=hdr,.ring=(uint32_t*)((uint8_t*)mem+ring),.dwords=layout->queue_bytes/4};
	}
	return 0;
}

int vcodec_queue_write(vcodec_queue*q,const vcodec_queue_layout*layout,
	const void*pkt,size_t bytes,bool*doorbell){
	uint32_t rd,wr,used,free_dw,n,first;
	const uint32_t*src=pkt;
	if(!q||!q->hdr||!q->ring||!layout||!pkt||!doorbell)return EINVAL;
	if(bytes<sizeof(uint32_t)||bytes>VCODEC_PKT_MAX||bytes%4||src[0]!=bytes)return EINVAL;
	rd=__atomic_load_n(&q->hdr->read_idx,__ATOMIC_ACQUIRE);
	wr=q->hdr->write_idx;
	if(rd>=q->dwords||wr>=q->dwords)return EPROTO;
	n=(uint32_t)(bytes/4);
	used=(wr+q->dwords-rd)%q->dwords;
	/* One dword stays free so a full ring never looks empty. */
	free_dw=q->dwords-1-used;
	if(n>free_dw)return ENOSPC;
	first=MIN(n,q->dwords-wr);
	memcpy(q->ring+wr,src,first*4);
	if(first<n)memcpy(q->ring,src+first,(n-first)*4);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_store_n(&q->hdr->write_idx,(wr+n)%q->dwords,__ATOMIC_RELEASE);
	*doorbell=!layout->doorbell_on_rx_req||__atomic_load_n(&q->hdr->rx_req,__ATOMIC_ACQUIRE);
	return 0;
}

int vcodec_queue_read(vcodec_queue*q,void*buf,size_t cap,size_t*bytes){
	uint32_t rd,wr,avail,size,n,first;
	uint8_t*dst=buf;
	if(!q||!q->hdr||!q->ring||!buf||!bytes)return EINVAL;
	*bytes=0;
	rd=q->hdr->read_idx;
	wr=__atomic_load_n(&q->hdr->write_idx,__ATOMIC_ACQUIRE);
	if(rd>=q->dwords||wr>=q->dwords)return EPROTO;
	if(rd==wr)return ENOENT;
	avail=(wr+q->dwords-rd)%q->dwords;
	/* The size word is read once; the copy below is what gets parsed. */
	size=__atomic_load_n(&q->ring[rd],__ATOMIC_RELAXED);
	/* A size off a dword boundary still fills its last dword; flooring it would desync the ring. */
	n=(uint32_t)(((uint64_t)size+3)/4);
	if(size<sizeof(uint32_t)||size>VCODEC_PKT_MAX||n>avail)return EPROTO;
	if(size>cap)return EMSGSIZE;
	first=MIN(size,(q->dwords-rd)*4);
	memcpy(dst,q->ring+rd,first);
	if(first<size)memcpy(dst+first,q->ring,size-first);
	memcpy(dst,&size,sizeof(size));
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	__atomic_store_n(&q->hdr->read_idx,(rd+n)%q->dwords,__ATOMIC_RELEASE);
	*bytes=size;
	return 0;
}
