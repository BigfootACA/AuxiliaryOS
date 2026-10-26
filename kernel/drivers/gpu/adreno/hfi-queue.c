/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<platform.h>
#include"adreno.h"

#define HFI_HEADER_SIZE(value) (((value)>>8)&0xffU)
#define HFI_MSG_TYPE_CMD 0U
#define HFI_QUEUE_TYPE_RESPONSE 1U
#define HFI_QUEUE_TYPE_DEBUG 2U
#define HFI_QUEUE_HEADER_OFFSET 24U
#define HFI_QUEUE_DATA_OFFSET 0x1000U

_Static_assert(sizeof(adreno_hfi_table_header)==24U,"HFI table header size");
_Static_assert(sizeof(adreno_hfi_queue_header)==48U,"HFI queue header size");

static void adreno_hfi_barrier(void){
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	mem_barrier();
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
}

static uint32_t adreno_hfi_index(uint32_t index,uint32_t count){
	return index>=count?index-count:index;
}

int adreno_hfi_init(
	adreno_hfi*hfi,void*buffer,size_t buffer_size,uint64_t dma_address,
	bool align_messages
){
	adreno_hfi_table_header*table;
	adreno_hfi_queue_header*headers;
	uint32_t type[ADRENO_HFI_QUEUE_COUNT]={0U,HFI_QUEUE_TYPE_RESPONSE,HFI_QUEUE_TYPE_DEBUG};
	if(!hfi||!buffer||((uintptr_t)buffer&3U)||buffer_size<ADRENO_HFI_BUFFER_BYTES||
		(dma_address&(ADRENO_HFI_QUEUE_BYTES-1U))||dma_address>UINT32_MAX||
		dma_address+ADRENO_HFI_BUFFER_BYTES>UINT32_MAX+UINT64_C(1))return EINVAL;
	memset(buffer,0,ADRENO_HFI_BUFFER_BYTES);
	memset(hfi,0,sizeof(*hfi));
	hfi->buffer=buffer;
	hfi->buffer_size=buffer_size;
	table=buffer;
	headers=(adreno_hfi_queue_header*)((uint8_t*)buffer+HFI_QUEUE_HEADER_OFFSET);
	table->size=(sizeof(*table)+ADRENO_HFI_QUEUE_COUNT*sizeof(*headers));
	table->qhdr0_offset=HFI_QUEUE_HEADER_OFFSET/sizeof(uint32_t);
	table->qhdr_size=sizeof(*headers)/sizeof(uint32_t);
	table->num_queues=ADRENO_HFI_QUEUE_COUNT;
	table->active_queues=ADRENO_HFI_QUEUE_COUNT;
	for(unsigned index=0;index<ADRENO_HFI_QUEUE_COUNT;index++){
		adreno_hfi_queue*queue=&hfi->queues[index];
		adreno_hfi_queue_header*header=&headers[index];
		uint32_t response_type=type[index];
		size_t offset=HFI_QUEUE_DATA_OFFSET+(size_t)index*ADRENO_HFI_QUEUE_BYTES;
		if(index&&!align_messages)response_type+=3U;
		spinlock_init(&queue->lock);
		queue->header=header;
		queue->data=(uint32_t*)((uint8_t*)buffer+offset);
		queue->align_messages=align_messages;
		*header=(adreno_hfi_queue_header){
			.status=1U,
			.iova=(uint32_t)(dma_address+offset),
			.type=(10U<<8)|response_type,
			.size=ADRENO_HFI_QUEUE_BYTES/sizeof(uint32_t),
			.rx_watermark=1U,
			.tx_watermark=1U,
			.rx_request=1U,
		};
	}
	adreno_hfi_barrier();
	return 0;
}

int adreno_hfi_queue_write(
	adreno_hfi_queue*queue,uint32_t id,const uint32_t*message,
	unsigned words,uint32_t*sequence
){
	uint32_t read,write,index,available,seq,count,needed;
	uintn_t flags;
	if(!queue||!queue->header||!queue->data||!message||!words||words>255U||id>255U)return EINVAL;
	count=queue->header->size;
	if(count!=ADRENO_HFI_QUEUE_BYTES/sizeof(uint32_t))return EBADMSG;
	flags=spinlock_lock_irqsave(&queue->lock);
	read=queue->header->read_index;
	write=queue->header->write_index;
	if(read>=count||write>=count||(queue->align_messages&&((read|write)&3U))){
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return EBADMSG;
	}
	adreno_hfi_barrier();
	seq=(queue->sequence+1U)%0xfffU;
	available=(read+count-write-1U)%count;
	needed=words;
	if(queue->align_messages)needed+=(4U-((write+words)&3U))&3U;
	if(needed>available){
		queue->header->dropped++;
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return ENOSPC;
	}
	queue->sequence=seq;
	index=write;
	for(unsigned word=0;word<words;word++){
		queue->data[index]=word?message[word]:(seq<<20)|(HFI_MSG_TYPE_CMD<<16)|(words<<8)|id;
		index=adreno_hfi_index(index+1U,count);
	}
	if(queue->align_messages){
		while(index&3U){
			queue->data[index]=0xfafafafaU;
			index=adreno_hfi_index(index+1U,count);
		}
	}
	adreno_hfi_barrier();
	queue->header->write_index=index;
	adreno_hfi_barrier();
	spinlock_unlock_irqrestore(&queue->lock,flags);
	if(sequence)*sequence=seq;
	return 0;
}

int adreno_hfi_queue_read(
	adreno_hfi_queue*queue,uint32_t*message,unsigned capacity,unsigned*words
){
	uint32_t read,write,index,count,header,size;
	uintn_t flags;
	if(words)*words=0;
	if(!queue||!queue->header||!queue->data||!message||!capacity||!words)return EINVAL;
	count=queue->header->size;
	if(count!=ADRENO_HFI_QUEUE_BYTES/sizeof(uint32_t))return EBADMSG;
	flags=spinlock_lock_irqsave(&queue->lock);
	read=queue->header->read_index;
	write=queue->header->write_index;
	if(read>=count||write>=count||(queue->align_messages&&((read|write)&3U))){
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return EBADMSG;
	}
	if(read==write){
		queue->header->rx_request=1U;
		adreno_hfi_barrier();
		write=queue->header->write_index;
		if(read==write){
			spinlock_unlock_irqrestore(&queue->lock,flags);
			return EAGAIN;
		}
		if(write>=count||(queue->align_messages&&(write&3U))){
			spinlock_unlock_irqrestore(&queue->lock,flags);
			return EBADMSG;
		}
	}
	adreno_hfi_barrier();
	header=queue->data[read];
	size=HFI_HEADER_SIZE(header);
	if(!size||size>(write+count-read)%count||
		(queue->align_messages&&((size+3U)&~3U)>(write+count-read)%count)){
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return EBADMSG;
	}
	if(size>capacity){
		spinlock_unlock_irqrestore(&queue->lock,flags);
		return EMSGSIZE;
	}
	index=read;
	for(unsigned word=0;word<size;word++){
		message[word]=queue->data[index];
		index=adreno_hfi_index(index+1U,count);
	}
	if(queue->align_messages)index=(index+3U)&~3U,index%=count;
	adreno_hfi_barrier();
	queue->header->read_index=index;
	adreno_hfi_barrier();
	spinlock_unlock_irqrestore(&queue->lock,flags);
	*words=size;
	return 0;
}
