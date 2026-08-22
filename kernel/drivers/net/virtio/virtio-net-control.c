/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO network control virtqueue commands.
 */

#define TAG "virtio-net"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<linux/if_ether.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include "virtio-net-private.h"

static int vnet_control_command(
	virtio_net*net,uint8_t class,uint8_t command,
	const void*payload,size_t length
){
	virtio_sg sg[3];
	void*cookie=NULL;
	uint32_t used;
	uintn_t flags;
	int r=0;
	if(unlikely(!net||!net->ctrlq||!payload||!length||length>sizeof(net->ctrl_payload)))RET(EINVAL);
	if((r=mutex_lock(&net->ctrl_lock))!=0)return SETERR(r);
	flags=spinlock_lock_irqsave(&net->lock);
	if(net->stopping)r=ENODEV;
	else if(net->ctrl_broken)r=EIO;
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(r)goto done;
	net->ctrl_header.class=class;
	net->ctrl_header.command=command;
	memcpy(net->ctrl_payload,payload,length);
	net->ctrl_ack=UINT8_MAX;
	sg[0]=(virtio_sg){
		.addr=&net->ctrl_header,
		.length=sizeof(net->ctrl_header),
		.device_writes=false,
	};
	sg[1]=(virtio_sg){
		.addr=net->ctrl_payload,
		.length=length,
		.device_writes=false,
	};
	sg[2]=(virtio_sg){
		.addr=&net->ctrl_ack,
		.length=sizeof(net->ctrl_ack),
		.device_writes=true,
	};
	if((r=virtio_queue_add(net->ctrlq,sg,ARRAY_SIZE(sg),&net->ctrl_header))!=0)goto done;
	(void)virtio_queue_kick(net->ctrlq);
	for(unsigned elapsed=0;elapsed<VNET_CTRL_TIMEOUT_MS;elapsed++){
		if((cookie=virtio_queue_get_buf(net->ctrlq,&used))!=NULL)break;
		task_msleep(1);
	}
	if(!cookie){
		flags=spinlock_lock_irqsave(&net->lock);
		net->ctrl_broken=true;
		spinlock_unlock_irqrestore(&net->lock,flags);
		r=ETIMEDOUT;
	}else if(cookie!=&net->ctrl_header)r=EPROTO;
	else if(used!=sizeof(net->ctrl_ack))r=EPROTO;
	else if(net->ctrl_ack==VIRTIO_NET_OK)r=0;
	else if(net->ctrl_ack==VIRTIO_NET_ERR)r=EIO;
	else r=EPROTO;
done:
	mutex_unlock(&net->ctrl_lock);
	if(r)return SETERR(r);
	return 0;
}

int vnet_set_mac_address(net_device*dev,const void*address,size_t length){
	virtio_net*net=vnet_from_dev(dev);
	const uint8_t*mac=address;
	int r;
	if(unlikely(!net||!mac||length!=ETH_ALEN||!ethernet_address_valid(mac)))RET(EADDRNOTAVAIL);
	if(
		!(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ))||
		!(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_MAC_ADDR))
	)RET(EOPNOTSUPP);
	if((r=vnet_control_command(net,VIRTIO_NET_CTRL_MAC,VIRTIO_NET_CTRL_MAC_ADDR_SET,mac,length))!=0)return r;
	memcpy(net->mac,mac,sizeof(net->mac));
	return 0;
}

static int vnet_set_rx_control(virtio_net*net,uint8_t command,bool enable){
	uint8_t state=enable?1U:0U;
	return vnet_control_command(net,VIRTIO_NET_CTRL_RX,command,&state,sizeof(state));
}

int vnet_set_rx_mode(net_device*dev,uint32_t flags){
	virtio_net*net=vnet_from_dev(dev);
	bool old_promisc,old_allmulti,promisc,allmulti;
	int r;
	if(unlikely(!net))RET(ENODEV);
	old_promisc=net->host_promisc;
	old_allmulti=net->host_allmulti;
	promisc=has_bit(flags,NETDEV_F_PROMISC);
	allmulti=has_bit(flags,NETDEV_F_ALLMULTI);
	if(promisc==old_promisc&&allmulti==old_allmulti)return 0;
	if(
		!(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ))||
		!(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_RX))
	)RET(EOPNOTSUPP);
	if(promisc!=old_promisc){
		if((r=vnet_set_rx_control(net,VIRTIO_NET_CTRL_RX_PROMISC,promisc))!=0)return r;
		net->host_promisc=promisc;
	}
	if(allmulti!=old_allmulti){
		if((r=vnet_set_rx_control(net,VIRTIO_NET_CTRL_RX_ALLMULTI,allmulti))!=0){
			if(promisc!=old_promisc&&vnet_set_rx_control(net,VIRTIO_NET_CTRL_RX_PROMISC,old_promisc)==0)
				net->host_promisc=old_promisc;
			return r;
		}
		net->host_allmulti=allmulti;
	}
	return 0;
}

int vnet_set_queue_pairs(virtio_net*net,uint16_t count){
	uint16_t pairs;
	if(unlikely(!net||!count||count>net->max_pair_count))RET(EINVAL);
	if(!(net->vdev->features&BIT(VIRTIO_NET_F_MQ)))return count==1?0:EOPNOTSUPP;
	pairs=vnet_le16(count);
	return vnet_control_command(
		net,VIRTIO_NET_CTRL_MQ,VIRTIO_NET_CTRL_MQ_VQ_PAIRS_SET,
		&pairs,sizeof(pairs)
	);
}
