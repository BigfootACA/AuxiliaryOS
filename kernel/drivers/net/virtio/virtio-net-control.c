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
#include<kernel/crypt/hwrng.h>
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
	unsigned sg_count;
	bool queued=false;
	int r=0;
	if(
		unlikely(
			!net||!net->ctrlq||(!payload&&length)||(payload&&!length)||
			length>sizeof(net->ctrl_payload)
		)
	)RET(EINVAL);
	if((r=mutex_lock(&net->ctrl_lock))!=0)return SETERR(r);
	flags=spinlock_lock_irqsave(&net->lock);
	if(net->stopping)r=ENODEV;
	else if(net->ctrl_broken)r=EIO;
	spinlock_unlock_irqrestore(&net->lock,flags);
	if(r)goto done;
	net->ctrl_header.class=class;
	net->ctrl_header.command=command;
	if(length)memcpy(net->ctrl_payload,payload,length);
	net->ctrl_ack=UINT8_MAX;
	sg[0]=(virtio_sg){
		.addr=&net->ctrl_header,
		.length=sizeof(net->ctrl_header),
		.device_writes=false,
	};
	sg_count=1;
	if(length)sg[sg_count++]=(virtio_sg){
		.addr=net->ctrl_payload,
		.length=length,
		.device_writes=false,
	};
	sg[sg_count++]=(virtio_sg){
		.addr=&net->ctrl_ack,
		.length=sizeof(net->ctrl_ack),
		.device_writes=true,
	};
	if((r=virtio_queue_add(net->ctrlq,sg,sg_count,&net->ctrl_header))!=0)goto done;
	queued=true;
	(void)virtio_queue_kick(net->ctrlq);
	for(unsigned elapsed=0;elapsed<VNET_CTRL_TIMEOUT_MS;elapsed++){
		flags=spinlock_lock_irqsave(&net->lock);
		cookie=virtio_queue_get_buf(net->ctrlq,&used);
		if(!cookie&&virtio_queue_is_broken(net->ctrlq))r=EIO;
		if(cookie||net->stopping||r==EIO){
			spinlock_unlock_irqrestore(&net->lock,flags);
			if(!cookie&&!r)r=ENODEV;
			break;
		}
		r=wait_queue_wait_guarded_irqsave_timeout(
			&net->ctrl_wait,&net->lock,&flags,1
		);
		spinlock_unlock_irqrestore(&net->lock,flags);
		if(r==EINTR||r==ENOTSUP){
			task_msleep(1);
			r=0;
		}else if(r==ETIMEDOUT)r=0;
		else if(r)break;
	}
	if(!cookie){
		if(!r)r=ETIMEDOUT;
	}else if(cookie!=&net->ctrl_header)r=EPROTO;
	else if(used!=sizeof(net->ctrl_ack))r=EPROTO;
	else if(net->ctrl_ack==VIRTIO_NET_OK)r=0;
	else if(net->ctrl_ack==VIRTIO_NET_ERR)r=EIO;
	else r=EPROTO;
done:
	if(queued&&!cookie&&r!=ENODEV){
		flags=spinlock_lock_irqsave(&net->lock);
		net->ctrl_broken=true;
		spinlock_unlock_irqrestore(&net->lock,flags);
	}
	mutex_unlock(&net->ctrl_lock);
	if(r)return SETERR(r);
	return 0;
}

bool vnet_ctrl_irq(virtio_queue*vq){
	virtio_net*net=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	uintn_t flags;
	bool active;
	if(!net)return false;
	flags=spinlock_lock_irqsave(&net->lock);
	active=net->ctrlq==vq;
	if(active)wait_queue_wake_all(&net->ctrl_wait);
	spinlock_unlock_irqrestore(&net->lock,flags);
	return active;
}

int vnet_ack_link_announce(virtio_net*net){
	return vnet_control_command(
		net,VIRTIO_NET_CTRL_ANNOUNCE,
		VIRTIO_NET_CTRL_ANNOUNCE_ACK,NULL,0
	);
}

int vnet_set_guest_offloads(virtio_net*net,uint64_t offloads){
	uint64_t value;
	uintn_t flags;
	int r;
	if(unlikely(!net||offloads&~net->guest_offloads_capable))RET(EINVAL);
	if(
		!(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ))||
		!(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_GUEST_OFFLOADS))
	)RET(EOPNOTSUPP);
	value=vnet_le64(offloads);
	if((r=vnet_control_command(
		net,VIRTIO_NET_CTRL_GUEST_OFFLOADS,
		VIRTIO_NET_CTRL_GUEST_OFFLOADS_SET,&value,sizeof(value)
	))!=0)return r;
	flags=spinlock_lock_irqsave(&net->lock);
	net->guest_offloads=offloads;
	spinlock_unlock_irqrestore(&net->lock,flags);
	return 0;
}

int vnet_set_mac_address(net_device*dev,const void*address,size_t length){
	virtio_net*net=vnet_from_dev(dev);
	const uint8_t*mac=address;
	int r;
	if(unlikely(!net||!mac||length!=ETH_ALEN||!ethernet_address_valid(mac)))RET(EADDRNOTAVAIL);
	if(
		(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ))&&
		(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_MAC_ADDR))
	){
		if((r=vnet_control_command(net,VIRTIO_NET_CTRL_MAC,VIRTIO_NET_CTRL_MAC_ADDR_SET,mac,length))!=0)return r;
	}else if(
		net->vdev->legacy&&(net->vdev->features&BIT(VIRTIO_NET_F_MAC))&&
		net->vdev->ops->write_config
	){
		if((r=net->vdev->ops->write_config(net->vdev,0,mac,length))!=0)return r;
	}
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
	)return 0;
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

static int vnet_vlan_rx_update(
	net_device*dev,uint16_t protocol,uint16_t vid,uint8_t command
){
	virtio_net*net=vnet_from_dev(dev);
	uint16_t value;
	(void)protocol;
	if(unlikely(!net))RET(ENODEV);
	if(
		!(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ))||
		!(net->vdev->features&BIT(VIRTIO_NET_F_CTRL_VLAN))
	)RET(EOPNOTSUPP);
	value=vnet_le16(vid);
	return vnet_control_command(
		net,VIRTIO_NET_CTRL_VLAN,command,&value,sizeof(value)
	);
}

int vnet_vlan_rx_add_vid(net_device*dev,uint16_t protocol,uint16_t vid){
	return vnet_vlan_rx_update(
		dev,protocol,vid,VIRTIO_NET_CTRL_VLAN_ADD
	);
}

int vnet_vlan_rx_kill_vid(net_device*dev,uint16_t protocol,uint16_t vid){
	return vnet_vlan_rx_update(
		dev,protocol,vid,VIRTIO_NET_CTRL_VLAN_DEL
	);
}

int vnet_prepare_rss(virtio_net*net,const uint8_t mac[ETH_ALEN]){
	static const uint8_t default_key[VNET_RSS_KEY_MAX]={
		0x6d,0x5a,0x56,0xda,0x25,0x5b,0x0e,0xc2,
		0x41,0x67,0x25,0x3d,0x43,0xa3,0x8f,0xb0,
		0xd0,0xca,0x2b,0xcb,0xae,0x7b,0x30,0xb4,
		0x77,0xcb,0x2d,0xa3,0x80,0x30,0xf2,0x0c,
		0x6a,0x42,0xb7,0x3b,0xbe,0xac,0x01,0xfa,
	};
	uint16_t table_limit,table_size=1;
	uint32_t hash_types;
	uint8_t key_size;
	bool rss,hash_report;
	if(unlikely(!net||!mac))RET(EINVAL);
	rss=(net->vdev->features&BIT(VIRTIO_NET_F_RSS))!=0;
	hash_report=(net->vdev->features&BIT(VIRTIO_NET_F_HASH_REPORT))!=0;
	if(!rss&&!hash_report)return 0;
	CHKRET(vnet_read_config(
		net->vdev,VNET_CONFIG_RSS_KEY_SIZE,&key_size,sizeof(key_size)
	));
	CHKRET(vnet_read_config(
		net->vdev,VNET_CONFIG_RSS_HASH_TYPES,&hash_types,sizeof(hash_types)
	));
	key_size=MIN(key_size,(uint8_t)VNET_RSS_KEY_MAX);
	hash_types=vnet_le32(hash_types)&VIRTIO_NET_RSS_HASH_TYPES;
	if(!key_size||!hash_types)RET(EPROTO);
	if(rss){
		CHKRET(vnet_read_config(
			net->vdev,VNET_CONFIG_RSS_TABLE_SIZE,&table_limit,sizeof(table_limit)
		));
		table_limit=MIN(vnet_le16(table_limit),(uint16_t)VNET_RSS_TABLE_MAX);
		if(!table_limit)RET(EPROTO);
		while((uint16_t)(table_size<<1)<=table_limit)table_size<<=1;
		net->rss_table_size=table_size;
		net->rss_enabled=true;
	}
	net->rss_key_size=key_size;
	net->rss_hash_types=hash_types;
	if(hwrng_read_random(net->rss_key,key_size,true)!=0)
		for(uint8_t i=0;i<key_size;i++)net->rss_key[i]=default_key[i]^mac[i%ETH_ALEN];
	net->hash_report=hash_report;
	return 0;
}

static void vnet_rss_store_le16(uint8_t*buffer,uint16_t value){
	buffer[0]=(uint8_t)value;
	buffer[1]=(uint8_t)(value>>8);
}

static void vnet_rss_store_le32(uint8_t*buffer,uint32_t value){
	buffer[0]=(uint8_t)value;
	buffer[1]=(uint8_t)(value>>8);
	buffer[2]=(uint8_t)(value>>16);
	buffer[3]=(uint8_t)(value>>24);
}

static int vnet_set_rss(virtio_net*net,uint16_t count){
	uint8_t config[VNET_RSS_CONFIG_MAX];
	size_t trailer,length;
	if(unlikely(!net->rss_table_size||!net->rss_key_size))RET(EINVAL);
	memzero(config,sizeof(config));
	vnet_rss_store_le32(config,net->rss_hash_types);
	vnet_rss_store_le16(config+4,(uint16_t)(net->rss_table_size-1U));
	for(uint16_t i=0;i<net->rss_table_size;i++)
		vnet_rss_store_le16(config+8U+2U*i,(uint16_t)(i%count));
	trailer=8U+2U*net->rss_table_size;
	vnet_rss_store_le16(config+trailer,count);
	config[trailer+2U]=net->rss_key_size;
	memcpy(config+trailer+3U,net->rss_key,net->rss_key_size);
	length=trailer+3U+net->rss_key_size;
	return vnet_control_command(
		net,VIRTIO_NET_CTRL_MQ,VIRTIO_NET_CTRL_MQ_RSS_CONFIG,
		config,length
	);
}

static int vnet_set_hash_report(virtio_net*net){
	uint8_t config[13U+VNET_RSS_KEY_MAX];
	size_t length;
	if(unlikely(!net->rss_key_size))RET(EINVAL);
	memzero(config,sizeof(config));
	vnet_rss_store_le32(config,net->rss_hash_types);
	config[12]=net->rss_key_size;
	memcpy(config+13,net->rss_key,net->rss_key_size);
	length=13U+net->rss_key_size;
	return vnet_control_command(
		net,VIRTIO_NET_CTRL_MQ,VIRTIO_NET_CTRL_MQ_HASH_CONFIG,
		config,length
	);
}

int vnet_set_queue_pairs(virtio_net*net,uint16_t count){
	uint16_t pairs;
	int r;
	if(unlikely(!net||!count||count>net->max_pair_count))RET(EINVAL);
	if(net->rss_enabled)return vnet_set_rss(net,count);
	if(net->hash_report&&(r=vnet_set_hash_report(net))!=0)return r;
	if(!(net->vdev->features&BIT(VIRTIO_NET_F_MQ)))return count==1?0:EOPNOTSUPP;
	pairs=vnet_le16(count);
	return vnet_control_command(
		net,VIRTIO_NET_CTRL_MQ,VIRTIO_NET_CTRL_MQ_VQ_PAIRS_SET,
		&pairs,sizeof(pairs)
	);
}
