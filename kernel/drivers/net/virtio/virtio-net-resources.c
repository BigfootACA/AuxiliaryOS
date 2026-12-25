/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO network configuration and DMA buffer resources.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<linux/if_ether.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/soc/dma.h>
#include<kernel/time/timer.h>
#include<kernel/virtio/virtio.h>
#include<kernel/mm/memory.h>
#include "virtio-net-private.h"

uint16_t vnet_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

uint32_t vnet_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

uint64_t vnet_le64(uint64_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

void vnet_make_local_mac(uint8_t mac[ETH_ALEN]){
	static uint32_t sequence=1;
	uint32_t value;
	uint64_t seed;
	if(hwrng_read_random(mac,ETH_ALEN,true)!=0){
		value=__atomic_fetch_add(&sequence,1,__ATOMIC_RELAXED);
		seed=timer_read_tick()^((uint64_t)value<<32)^value;
		for(unsigned i=0;i<ETH_ALEN;i++){
			seed=seed*UINT64_C(6364136223846793005)+UINT64_C(1442695040888963407);
			mac[i]=(uint8_t)(seed>>56);
		}
	}
	mac[0]=(mac[0]&0xfeU)|0x02U;
}

uint16_t vnet_queue_size(virtio_device*vdev,uint16_t index){
	uint16_t size=vdev->ops->get_queue_size(vdev,index);
	uint16_t selected=1;
	if(!size)return 0;
	if(size>VNET_QUEUE_MAX)size=VNET_QUEUE_MAX;
	while((uint16_t)(selected<<1)<=size)selected<<=1;
	return selected;
}

int vnet_alloc_buffers(
	virtio_net*net,vnet_buffer**out,uint16_t count,size_t size
){
	vnet_buffer*buffers;
	if(unlikely(!net||!out||!count||!size))RET(EINVAL);
	buffers=kvzalloc(sizeof(*buffers)*count);
	if(unlikely(!buffers))RET(ENOMEM);
	for(uint16_t i=0;i<count;i++){
		buffers[i].size=size;
		buffers[i].data=dma_alloc_coherent(net->vdev->dev,buffers[i].size,&buffers[i].dma);
		if(!buffers[i].data){
			for(uint16_t j=0;j<i;j++)
				dma_free_coherent(net->vdev->dev,buffers[j].size,buffers[j].data,buffers[j].dma);
			kvfree(buffers);
			RET(ENOMEM);
		}
	}
	*out=buffers;
	return 0;
}

void vnet_free_buffers(virtio_net*net,vnet_buffer*buffers,uint16_t count){
	if(!buffers)return;
	for(uint16_t i=0;i<count;i++)if(buffers[i].data)
		dma_free_coherent(net->vdev->dev,buffers[i].size,buffers[i].data,buffers[i].dma);
	kvfree(buffers);
}

int vnet_read_config(virtio_device*vdev,size_t off,void*buf,size_t len){
	if(unlikely(!vdev->ops->read_config))RET(ENOTSUP);
	return vdev->ops->read_config(vdev,off,buf,len);
}
