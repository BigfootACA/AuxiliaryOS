/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include<platform.h>
#include"pci.h"
#include"hal-srng.h"

int ath12k_dma_alloc(device*dev,struct ath12k_dma_buf*buf,size_t size){
	int r,cleanup;
	if(!buf||buf->cpu||!size)return EINVAL;
	if(size>dma_max_coherent_size(dev))return E2BIG;
	buf->cpu=dma_alloc_coherent(dev,size,&buf->dma);
	if(!buf->cpu){
		r=errno?:ENOMEM;
		cleanup=dma_cleanup_failed_coherent(dev);
		return cleanup?:r;
	}
	buf->size=size;
	memset(buf->cpu,0,size);
	return 0;
}

int ath12k_dma_free(device*dev,struct ath12k_dma_buf*buf){
	int r;
	if(!buf)return EINVAL;
	if(!buf->cpu)return 0;
	r=dma_free_coherent_checked(dev,buf->size,buf->cpu,buf->dma);
	if(!r)*buf=(struct ath12k_dma_buf){0};
	return r;
}

int ath12k_ring_free(struct ath12k_ring*ring,bool dma_stopped){
	device*dev;
	int r,first;
	if(!ring)return EINVAL;
	if(ring->published&&!dma_stopped)return EBUSY;
	if(!ring->ar)return 0;
	dev=pci_dma_device(ring->ar->pdev);
	first=ath12k_dma_free(dev,&ring->local);
	r=ath12k_dma_free(dev,&ring->remote);
	if(!first)first=r;
	r=ath12k_dma_free(dev,&ring->desc);
	if(!first)first=r;
	r=dma_cleanup_failed_coherent(dev);
	if(!first)first=r;
	if(!first)*ring=(struct ath12k_ring){0};
	return first;
}

int ath12k_ring_alloc(struct ath12k_pci*ar,struct ath12k_ring*ring,
	const struct ath12k_ring_layout*layout,unsigned count){
	device*dev;
	int r,cleanup;
	if(!ar||!ar->pdev||!ring||!layout)return EINVAL;
	if(ring->ar||ring->desc.cpu||ring->remote.cpu||ring->local.cpu)return EBUSY;
	if(count<2||(count&(count-1))||!layout->words||layout->words>255||
		layout->id>255||!layout->max_words||layout->max_words>0xfffff||
		count>layout->max_words/layout->words)return EINVAL;
	if(layout->idle&&(layout->destination||layout->firmware))return EINVAL;
	if(!layout->firmware&&((layout->config&3)||(layout->doorbell&3)||
		layout->config>0x2000000-0x54||layout->doorbell>0x2000000-(layout->destination?4:8)||
		(layout->destination&&layout->doorbell<4)))return EINVAL;
	*ring=(struct ath12k_ring){.ar=ar,.layout=*layout,.count=count,.total=count*layout->words};
	dev=pci_dma_device(ar->pdev);
	if((r=ath12k_dma_alloc(dev,&ring->desc,(size_t)ring->total*4)))goto fail;
	if((r=ath12k_dma_alloc(dev,&ring->remote,4)))goto fail;
	if(layout->firmware)if((r=ath12k_dma_alloc(dev,&ring->local,4)))goto fail;
	if((ring->desc.dma>>40)||(ring->remote.dma>>40)||(ring->local.dma>>40)){r=ERANGE;goto fail;}
	return 0;
fail:
	cleanup=ath12k_ring_free(ring,false);
	return cleanup?:r;
}

int ath12k_ring_program(struct ath12k_ring*ring,uint64_t msi,unsigned message){
	struct ath12k_pci*ar=ring?ring->ar:NULL;
	uint32_t base,value,enable,mask;
	int r;
	if(!ar||ring->layout.firmware||!ring->desc.cpu||!ring->remote.cpu||(msi>>40))return EINVAL;
	if(ring->published)return EALREADY;
	base=ring->layout.config;
	enable=BIT(6)|(ring->layout.destination?0:BIT(1));
	if(ring->layout.idle)enable|=BIT(0);
	mask=BIT(6)|BIT(1)|(ring->layout.idle?BIT(0):0);
	ring->published=true;
	#define write(_off,_value) do{if((r=ath12k_pci_write32(ar,base+(_off),(_value))))return r;}while(0)
	write(0x10,0);
	write(0x48,(uint32_t)msi);
	write(0x4c,(uint32_t)(msi>>32)|(msi?BIT(8):0));
	write(0x50,message);
	write(0,(uint32_t)ring->desc.dma);
	write(4,(uint32_t)(ring->desc.dma>>32)|(ring->total<<8));
	write(8,ring->layout.words|(ring->layout.destination?ring->layout.id<<8:0));
	if(ring->layout.destination){
		write(0x24,(125U<<16)|ring->layout.words);
		write(0x14,(uint32_t)ring->remote.dma);
		write(0x18,(uint32_t)(ring->remote.dma>>32));
	}else{
		write(0x30,(1000U<<16)|ring->layout.words);
		write(0x34,0);
		if(!ring->layout.idle){
			write(0x1c,(uint32_t)ring->remote.dma);
			write(0x20,(uint32_t)(ring->remote.dma>>32));
		}
	}
	ring->position=ring->reaped=0;
	__atomic_store_n((uint32_t*)ring->remote.cpu,0,__ATOMIC_RELAXED);
	if((r=ath12k_pci_write32(ar,ring->layout.doorbell,0)))return r;
	if((r=ath12k_pci_write32(ar,ring->layout.destination?
		ring->layout.doorbell-4:ring->layout.doorbell+4,0)))return r;
	mem_barrier();
	write(0x10,enable);
	#undef write
	if((r=ath12k_pci_read32(ar,base+0x10,&value)))return r;
	if((value&mask)!=enable)return EIO;
	ring->ready=true;
	return 0;
}

int ath12k_ring_program_shared(struct ath12k_ring*ring){
	if(!ring||!ring->ar||!ring->layout.firmware||!ring->desc.cpu||
		!ring->remote.cpu||!ring->local.cpu)return EINVAL;
	if(ring->published)return EALREADY;
	ring->position=ring->reaped=0;
	__atomic_store_n((uint32_t*)ring->remote.cpu,0,__ATOMIC_RELAXED);
	__atomic_store_n((uint32_t*)ring->local.cpu,0,__ATOMIC_RELAXED);
	mem_barrier();
	ring->published=ring->ready=true;
	return 0;
}

static int remote_position(struct ath12k_ring*ring,uint32_t*position){
	uint32_t value;
	if(!ring||!ring->ar||!ring->remote.cpu||!ring->desc.cpu)return EINVAL;
	if(ring->layout.firmware&&!ring->local.cpu)return EINVAL;
	if(!ring->ready)return ENOTCONN;
	value=le32toh(__atomic_load_n((uint32_t*)ring->remote.cpu,__ATOMIC_ACQUIRE));
	if(value>=ring->total||value%ring->layout.words)return EBADMSG;
	if(!ring->layout.destination){
		uint32_t consumed=(value+ring->total-ring->reaped)%ring->total;
		uint32_t pending=(ring->position+ring->total-ring->reaped)%ring->total;
		if(consumed>pending)return EBADMSG;
	}
	mem_barrier();
	*position=value;
	return 0;
}

int ath12k_ring_get(struct ath12k_ring*ring,void**desc,unsigned*index){
	uint32_t remote,next;
	int r;
	if(!desc||!index)return EINVAL;
	*desc=NULL;
	if(!ring)return EINVAL;
	ring->polls++;
	if((r=remote_position(ring,&remote))){ring->errors++;return r;}
	next=(ring->position+ring->layout.words)%ring->total;
	if(ring->layout.destination?ring->position==remote:next==ring->reaped){ring->empty++;return EAGAIN;}
	*desc=(uint8_t*)ring->desc.cpu+ring->position*4;
	*index=ring->position/ring->layout.words;
	return 0;
}

int ath12k_ring_advance(struct ath12k_ring*ring){
	void*desc;
	unsigned index;
	int r=ath12k_ring_get(ring,&desc,&index);
	if(r)return r;
	ring->position=(ring->position+ring->layout.words)%ring->total;
	ring->advanced++;
	mem_barrier();
	if(ring->layout.firmware){
		__atomic_store_n((uint32_t*)ring->local.cpu,htole32(ring->position),__ATOMIC_RELEASE);
		return 0;
	}
	return ath12k_pci_write32(ring->ar,ring->layout.doorbell,ring->position);
}

int ath12k_ring_reap(struct ath12k_ring*ring,unsigned*index){
	uint32_t remote;
	int r;
	if(!ring||ring->layout.destination||!index)return EINVAL;
	if(ring->layout.idle)return ENOTSUP;
	ring->polls++;
	if((r=remote_position(ring,&remote))){ring->errors++;return r;}
	if(ring->reaped==remote){ring->empty++;return EAGAIN;}
	*index=ring->reaped/ring->layout.words;
	ring->reaped=(ring->reaped+ring->layout.words)%ring->total;
	ring->reaps++;
	return 0;
}

int ath12k_ring_snapshot(struct ath12k_ring*ring,uint32_t*remote){
	if(!remote)return EINVAL;
	if(ring&&ring->layout.idle)return ENOTSUP;
	return remote_position(ring,remote);
}
