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
#include<kernel/soc/dma.h>
#include<kernel/virtio/virtio.h>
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

void vnet_make_local_mac(uint8_t mac[ETH_ALEN]){
	static uint32_t sequence=1;
	uint32_t value=__atomic_fetch_add(&sequence,1,__ATOMIC_RELAXED);
	mac[0]=0x02;
	mac[1]=0x00;
	mac[2]=0x00;
	mac[3]=(uint8_t)(value>>16);
	mac[4]=(uint8_t)(value>>8);
	mac[5]=(uint8_t)value;
}

uint16_t vnet_queue_size(virtio_device*vdev,uint16_t index){
	uint16_t size=vdev->ops->get_queue_size(vdev,index);
	uint16_t selected=1;
	if(!size)return 0;
	if(size>VNET_QUEUE_MAX)size=VNET_QUEUE_MAX;
	while((uint16_t)(selected<<1)<=size)selected<<=1;
	return selected;
}

int vnet_alloc_buffers(virtio_net*net,vnet_buffer**out,uint16_t count){
	vnet_buffer*buffers;
	if(unlikely(!out||!count))RET(EINVAL);
	buffers=zalloc(sizeof(*buffers)*count);
	if(unlikely(!buffers))RET(ENOMEM);
	for(uint16_t i=0;i<count;i++){
		buffers[i].size=net->buffer_size;
		buffers[i].data=dma_alloc_coherent(net->vdev->dev,buffers[i].size,&buffers[i].dma);
		if(!buffers[i].data){
			for(uint16_t j=0;j<i;j++)
				dma_free_coherent(net->vdev->dev,buffers[j].size,buffers[j].data,buffers[j].dma);
			free(buffers);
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
	free(buffers);
}

int vnet_read_config(virtio_device*vdev,size_t off,void*buf,size_t len){
	if(unlikely(!vdev->ops->read_config))RET(ENOTSUP);
	return vdev->ops->read_config(vdev,off,buf,len);
}
