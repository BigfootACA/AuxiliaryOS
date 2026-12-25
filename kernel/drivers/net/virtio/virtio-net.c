/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Modern VirtIO network device lifecycle and feature negotiation.
 */

#define TAG "virtio-net"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/soc/dma.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/virtio/virtio.h>
#include "virtio-net-private.h"

#define VNET_CTRL_DEPENDENT_FEATURES ( \
	BIT(VIRTIO_NET_F_CTRL_GUEST_OFFLOADS)|BIT(VIRTIO_NET_F_CTRL_RX)|BIT(VIRTIO_NET_F_CTRL_VLAN)| \
	BIT(VIRTIO_NET_F_GUEST_ANNOUNCE)|BIT(VIRTIO_NET_F_MQ)| \
	BIT(VIRTIO_NET_F_CTRL_MAC_ADDR)|BIT(VIRTIO_NET_F_HASH_REPORT)| \
	BIT(VIRTIO_NET_F_RSS) \
)
#define VNET_CTRL_PAYLOAD_FEATURES ( \
	BIT(VIRTIO_NET_F_CTRL_GUEST_OFFLOADS)|BIT(VIRTIO_NET_F_CTRL_RX)|BIT(VIRTIO_NET_F_CTRL_VLAN)| \
	BIT(VIRTIO_NET_F_MQ)|BIT(VIRTIO_NET_F_CTRL_MAC_ADDR)| \
	BIT(VIRTIO_NET_F_HASH_REPORT)|BIT(VIRTIO_NET_F_RSS) \
)
#define VNET_HOST_TSO_FEATURES ( \
	BIT(VIRTIO_NET_F_HOST_TSO4)|BIT(VIRTIO_NET_F_HOST_TSO6) \
)
#define VNET_GUEST_TSO_FEATURES ( \
	BIT(VIRTIO_NET_F_GUEST_TSO4)|BIT(VIRTIO_NET_F_GUEST_TSO6) \
)
#define VNET_GUEST_USO_FEATURES ( \
	BIT(VIRTIO_NET_F_GUEST_USO4)|BIT(VIRTIO_NET_F_GUEST_USO6) \
)
#define VNET_GUEST_GRO_FEATURES ( \
	VNET_GUEST_TSO_FEATURES|VNET_GUEST_USO_FEATURES|BIT(VIRTIO_NET_F_GUEST_ECN) \
)
#define VNET_GUEST_OFFLOAD_FEATURES ( \
	BIT(VIRTIO_NET_F_GUEST_CSUM)|VNET_GUEST_GRO_FEATURES|BIT(VIRTIO_NET_F_GUEST_HDRLEN) \
)

virtio_net*vnet_from_dev(net_device*dev){
	virtio_net**private=netdev_priv(dev);
	return private?*private:NULL;
}

static int vnet_open(net_device*dev){
	virtio_net*net=vnet_from_dev(dev);
	uintn_t flags;
	bool carrier;
	int r;
	if(unlikely(!net))RET(ENODEV);
	flags=spinlock_lock_irqsave(&net->lock);
	if(net->stopping){
		spinlock_unlock_irqrestore(&net->lock,flags);
		RET(ENODEV);
	}
	net->admin_up=true;
	spinlock_unlock_irqrestore(&net->lock,flags);
	if((r=vnet_link_up(net,&carrier))==0&&carrier)
		r=vnet_update_link_settings(net);
	flags=spinlock_lock_irqsave(&net->lock);
	if(!r&&net->stopping)r=ENODEV;
	if(!r){
		net->carrier_up=carrier;
		r=netdev_set_carrier(dev,carrier);
	}
	if(r){
		net->admin_up=false;
		net->carrier_up=false;
	}
	spinlock_unlock_irqrestore(&net->lock,flags);
	return r;
}

static int vnet_stop(net_device*dev){
	virtio_net*net=vnet_from_dev(dev);
	uintn_t flags;
	if(unlikely(!net))RET(ENODEV);
	flags=spinlock_lock_irqsave(&net->lock);
	net->admin_up=false;
	net->carrier_up=false;
	spinlock_unlock_irqrestore(&net->lock,flags);
	return netdev_set_carrier(dev,false);
}

static void vnet_stop_workers(virtio_net*net){
	uintn_t flags;
	if(unlikely(!net))return;
	flags=spinlock_lock_irqsave(&net->lock);
	net->stopping=true;
	net->admin_up=false;
	net->carrier_up=false;
	wait_queue_wake_all(&net->config_wait);
	spinlock_unlock_irqrestore(&net->lock,flags);
	for(uint16_t i=0;i<net->pair_count;i++){
		vnet_queue_pair*pair=&net->pairs[i];
		flags=spinlock_lock_irqsave(&pair->lock);
		pair->stopping=true;
		wait_queue_wake_all(&pair->rx_wait);
		spinlock_unlock_irqrestore(&pair->lock,flags);
	}
	for(uint16_t i=0;i<net->pair_count;i++)if(net->pairs[i].rx_worker){
		(void)task_join(net->pairs[i].rx_worker,NULL);
		net->pairs[i].rx_worker=NULL;
	}
	if(net->config_worker){
		(void)task_join(net->config_worker,NULL);
		net->config_worker=NULL;
	}
}

static int vnet_set_mtu(net_device*dev,uint32_t mtu){
	virtio_net*net=vnet_from_dev(dev);
	size_t payload_capacity;
	if(unlikely(!net))RET(ENODEV);
	if(unlikely(net->header_length>net->buffer_size))RET(EINVAL);
	payload_capacity=net->buffer_size-net->header_length;
	if(
		unlikely(
			payload_capacity<ETH_HLEN||mtu<ETH_MIN_MTU||mtu>ETH_MAX_MTU||
			(size_t)mtu>payload_capacity-ETH_HLEN
		)
	)RET(EINVAL);
	uintn_t flags=spinlock_lock_irqsave(&net->lock);
	net->mtu=(uint16_t)mtu;
	spinlock_unlock_irqrestore(&net->lock,flags);
	return 0;
}

static int vnet_set_features(net_device*dev,uint64_t features){
	virtio_net*net=vnet_from_dev(dev);
	uint64_t offloads;
	if(unlikely(!net))RET(ENODEV);
	if(!((dev->features^features)&NETDEV_FEATURE_GRO_HW))return 0;
	offloads=net->guest_offloads_capable;
	if(!(features&NETDEV_FEATURE_GRO_HW))offloads&=~VNET_GUEST_GRO_FEATURES;
	return vnet_set_guest_offloads(net,offloads);
}

static const net_device_ops vnet_ops={
	.open=vnet_open,
	.stop=vnet_stop,
	.start_xmit=vnet_start_xmit,
	.start_xmit_offload=vnet_start_xmit_offload,
	.set_mtu=vnet_set_mtu,
	.set_mac_address=vnet_set_mac_address,
	.set_rx_mode=vnet_set_rx_mode,
	.set_features=vnet_set_features,
	.vlan_rx_add_vid=vnet_vlan_rx_add_vid,
	.vlan_rx_kill_vid=vnet_vlan_rx_kill_vid,
};

static uint16_t vnet_online_cpu_count(void){
	size_t count=0;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(processor&&__atomic_load_n(&processor->status,__ATOMIC_ACQUIRE)==CPU_RUNNING)count++;
	}
	if(!count)count=1;
	return (uint16_t)MIN(count,(size_t)UINT16_MAX);
}

static void vnet_free_pairs(virtio_net*net){
	if(!net||!net->pairs)return;
	for(uint16_t i=0;i<net->pair_count;i++){
		vnet_queue_pair*pair=&net->pairs[i];
		if(pair->txq)virtio_queue_delete(pair->txq);
		if(pair->rxq)virtio_queue_delete(pair->rxq);
		vnet_free_buffers(net,pair->tx,pair->tx_count);
		vnet_free_buffers(net,pair->gso_tx,pair->gso_tx_count);
		vnet_free_buffers(net,pair->rx,pair->rx_count);
		free(pair->rx_frame);
	}
	free(net->pairs);
	net->pairs=NULL;
}

static int vnet_create_pair(virtio_net*net,vnet_queue_pair*pair,uint16_t index){
	uint16_t rx_index=(uint16_t)(index*2U);
	uint16_t tx_index=(uint16_t)(rx_index+1U);
	virtio_sg sg;
	int r;
	pair->net=net;
	pair->index=index;
	spinlock_init(&pair->lock);
	pair->rx_wait=(wait_queue)wait_queue_initiator("virtio-net-rx");
	pair->rx_completed=(list_queue)list_queue_initiator;
	pair->rx_count=vnet_queue_size(net->vdev,rx_index);
	pair->tx_count=vnet_queue_size(net->vdev,tx_index);
	if(
		!pair->rx_count||!pair->tx_count||
		(
			net->vdev->legacy&&
			!(net->vdev->features&BIT(VNET_F_ANY_LAYOUT))&&
			pair->tx_count<2U
		)
	)RET(ENOSPC);
	pair->rxq=virtio_queue_create(net->vdev,rx_index,pair->rx_count);
	if(pair->rxq)pair->txq=virtio_queue_create(net->vdev,tx_index,pair->tx_count);
	if(!pair->rxq||!pair->txq)RET(errno?:ENOMEM);
	pair->rx_count=pair->rxq->size;
	pair->tx_count=pair->txq->size;
	virtio_queue_set_callback(pair->rxq,vnet_irq);
	virtio_queue_set_callback(pair->txq,vnet_irq);
	pair->rx_frame_size=net->guest_gso?VNET_GSO_MAX_SIZE:(size_t)net->mtu+ETH_HLEN;
	pair->rx_frame=malloc(pair->rx_frame_size);
	if(unlikely(!pair->rx_frame))RET(ENOMEM);
	if((r=vnet_alloc_buffers(net,&pair->rx,pair->rx_count,net->buffer_size))!=0)return r;
	if((r=vnet_alloc_buffers(net,&pair->tx,pair->tx_count,net->buffer_size))!=0)return r;
	if(net->gso_buffer_size){
		pair->gso_tx_count=MIN(pair->tx_count,(uint16_t)VNET_GSO_TX_BUFFERS);
		if((r=vnet_alloc_buffers(
			net,&pair->gso_tx,pair->gso_tx_count,net->gso_buffer_size
		))!=0)return r;
	}
	for(uint16_t i=0;i<pair->rx_count;i++){
		sg=(virtio_sg){
			.addr=pair->rx[i].data,
			.length=pair->rx[i].size,
			.device_writes=true,
			.dma=pair->rx[i].dma,
			.dma_mapped=true,
		};
		memzero(pair->rx[i].data,net->header_length);
		if((r=virtio_queue_add(pair->rxq,&sg,1,&pair->rx[i]))!=0)return r;
	}
	/* Publish every initial receive buffer before the device is made ready. */
	virtio_queue_kick(pair->rxq);
	return 0;
}

static int vnet_probe(virtio_device*vdev){
	virtio_net*net;
	net_device*dev=NULL;
	uint64_t wanted;
	uint8_t mac[ETH_ALEN];
	uint16_t mtu=VNET_DEFAULT_MTU,configured_mtu,ctrl_index=2,ctrl_size=0,ctrl_min=2;
	bool invalid_configured_mac=false;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_NET))RET(EINVAL);
	if(unlikely(!(net=zalloc(sizeof(*net)))))RET(ENOMEM);
	spinlock_init(&net->lock);
	mutex_init(&net->ctrl_lock,"virtio-net-control");
	net->ctrl_wait=(wait_queue)wait_queue_initiator("virtio-net-control");
	net->config_wait=(wait_queue)wait_queue_initiator("virtio-net-config");
	net->vdev=vdev;
	vdev->driver_data=net;
	vdev->config_changed=vnet_config_changed;
	if(
		!(vdev->device_features&BIT(VIRTIO_NET_F_CTRL_VQ))&&
		(vdev->device_features&VNET_CTRL_DEPENDENT_FEATURES)
	){
		r=EINVAL;
		goto fail;
	}
	wanted=BIT(VIRTIO_NET_F_CSUM)|BIT(VIRTIO_NET_F_GUEST_CSUM)|
		BIT(VIRTIO_NET_F_MAC)|BIT(VIRTIO_NET_F_MTU)|BIT(VIRTIO_NET_F_MRG_RXBUF)|
		BIT(VIRTIO_NET_F_STATUS)|BIT(VIRTIO_NET_F_CTRL_VQ)|
		BIT(VIRTIO_NET_F_GUEST_HDRLEN)|
		BIT(VIRTIO_NET_F_SPEED_DUPLEX);
	if(vdev->device_features&BIT(VIRTIO_NET_F_CSUM)){
		wanted|=vdev->device_features&VNET_HOST_TSO_FEATURES;
		wanted|=vdev->device_features&BIT(VIRTIO_NET_F_HOST_USO);
		if((wanted&VNET_HOST_TSO_FEATURES)&&
			(vdev->device_features&BIT(VIRTIO_NET_F_HOST_ECN)))
			wanted|=BIT(VIRTIO_NET_F_HOST_ECN);
	}
	if(
		(vdev->device_features&BIT(VIRTIO_NET_F_GUEST_CSUM))&&
		(vdev->device_features&BIT(VIRTIO_NET_F_MRG_RXBUF))
	){
		wanted|=vdev->device_features&VNET_GUEST_TSO_FEATURES;
		wanted|=vdev->device_features&VNET_GUEST_USO_FEATURES;
		if((wanted&VNET_GUEST_TSO_FEATURES)&&
			(vdev->device_features&BIT(VIRTIO_NET_F_GUEST_ECN)))
			wanted|=BIT(VIRTIO_NET_F_GUEST_ECN);
	}
	if(vdev->legacy)wanted|=BIT(VNET_F_ANY_LAYOUT);
	if(vdev->device_features&BIT(VIRTIO_NET_F_CTRL_VQ))
		wanted|=BIT(VIRTIO_NET_F_CTRL_GUEST_OFFLOADS)|BIT(VIRTIO_NET_F_CTRL_RX)|BIT(VIRTIO_NET_F_CTRL_VLAN)|
			BIT(VIRTIO_NET_F_MQ)|
			BIT(VIRTIO_NET_F_GUEST_ANNOUNCE)|BIT(VIRTIO_NET_F_CTRL_MAC_ADDR)|
			BIT(VIRTIO_NET_F_HASH_REPORT)|BIT(VIRTIO_NET_F_RSS);
	if(vdev->device_features&BIT(VIRTIO_NET_F_MTU)){
		if((r=vnet_read_config(vdev,10,&configured_mtu,sizeof(configured_mtu)))!=0)goto fail;
		configured_mtu=vnet_le16(configured_mtu);
		if(configured_mtu<ETH_MIN_MTU||configured_mtu>ETH_MAX_MTU)
			wanted&=~BIT(VIRTIO_NET_F_MTU);
	}
	r=virtio_negotiate_features(vdev,wanted);
	if(unlikely(r!=0))goto fail;
	memzero(mac,sizeof(mac));
	if(vdev->features&BIT(VIRTIO_NET_F_MAC)){
		if((r=vnet_read_config(vdev,0,mac,sizeof(mac)))!=0)goto fail;
		if(!ethernet_address_valid(mac)){
			log_warn("virtio-net: device supplied an invalid MAC address");
			if(!(vdev->features&BIT(VIRTIO_NET_F_CTRL_MAC_ADDR))){
				r=EADDRNOTAVAIL;
				goto fail;
			}
			vnet_make_local_mac(mac);
			invalid_configured_mac=true;
		}
	}else vnet_make_local_mac(mac);
	if(vdev->features&BIT(VIRTIO_NET_F_MTU)){
		if((r=vnet_read_config(vdev,10,&configured_mtu,sizeof(configured_mtu)))!=0)goto fail;
		configured_mtu=vnet_le16(configured_mtu);
		if(configured_mtu<ETH_MIN_MTU||configured_mtu>ETH_MAX_MTU){
			r=EINVAL;
			goto fail;
		}
		mtu=configured_mtu;
	}
	net->max_pair_count=1;
	if(vdev->features&(BIT(VIRTIO_NET_F_MQ)|BIT(VIRTIO_NET_F_RSS))){
		uint16_t configured;
		if((r=vnet_read_config(vdev,8,&configured,sizeof(configured)))!=0)goto fail;
		configured=vnet_le16(configured);
		if(configured&&configured<=VIRTIO_NET_CTRL_MQ_VQ_PAIRS_MAX&&configured<=UINT16_MAX/2U)
			net->max_pair_count=configured;
	}
	if((r=vnet_prepare_rss(net,mac))!=0)goto fail;
	net->pair_count=MIN(net->max_pair_count,vnet_online_cpu_count());
	ctrl_index=(uint16_t)(net->max_pair_count*2U);
	if(vdev->features&BIT(VIRTIO_NET_F_CTRL_VQ)){
		ctrl_size=vnet_queue_size(vdev,ctrl_index);
		if(vdev->features&VNET_CTRL_PAYLOAD_FEATURES)ctrl_min=3;
		if(ctrl_size<ctrl_min){
			r=ENOSPC;
			goto fail;
		}
	}
	net->mergeable_rx=(vdev->features&BIT(VIRTIO_NET_F_MRG_RXBUF))!=0;
	net->guest_offloads_capable=vdev->features&VNET_GUEST_OFFLOAD_FEATURES;
	net->guest_offloads=net->guest_offloads_capable;
	net->guest_gso=(net->guest_offloads_capable&VNET_GUEST_GRO_FEATURES)!=0;
	if(net->hash_report)net->header_length=VNET_HASH_HDR_LEN;
	else net->header_length=net->mergeable_rx||
		(vdev->features&BIT(VIRTIO_F_VERSION_1))?VNET_MRG_HDR_LEN:VNET_HDR_LEN;
	net->mtu=mtu;
	net->buffer_size=net->header_length+(size_t)mtu+ETH_HLEN;
	if(vdev->features&(VNET_HOST_TSO_FEATURES|BIT(VIRTIO_NET_F_HOST_USO)))
		net->gso_buffer_size=net->header_length+VNET_GSO_MAX_SIZE;
	net->pairs=zalloc(sizeof(*net->pairs)*net->pair_count);
	if(unlikely(!net->pairs)){
		r=ENOMEM;
		goto fail;
	}
	for(uint16_t i=0;i<net->pair_count;i++)
		if((r=vnet_create_pair(net,&net->pairs[i],i))!=0)goto fail_queue;
	if(ctrl_size){
		if(!(net->ctrlq=virtio_queue_create(vdev,ctrl_index,ctrl_size))){
			r=errno?:ENOMEM;
			goto fail_queue;
		}
		virtio_queue_set_callback(net->ctrlq,vnet_ctrl_irq);
	}
	memcpy(net->mac,mac,sizeof(net->mac));
	if(unlikely(!(dev=netdev_alloc(sizeof(virtio_net*),"eth%d",&vnet_ops)))){
		r=ENOMEM;
		goto fail_queue;
	}
	*(virtio_net**)netdev_priv(dev)=net;
	dev->parent=vdev->dev;
	dev->type=ARPHRD_ETHER;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	if(vdev->features&BIT(VIRTIO_NET_F_CSUM))dev->hw_features|=NETDEV_FEATURE_TX_CHECKSUM;
	if(vdev->features&BIT(VIRTIO_NET_F_HOST_TSO4))dev->hw_features|=NETDEV_FEATURE_TSO4;
	if(vdev->features&BIT(VIRTIO_NET_F_HOST_TSO6))dev->hw_features|=NETDEV_FEATURE_TSO6;
	if(vdev->features&BIT(VIRTIO_NET_F_HOST_ECN))dev->hw_features|=NETDEV_FEATURE_TSO_ECN;
	if(vdev->features&BIT(VIRTIO_NET_F_HOST_USO))dev->hw_features|=NETDEV_FEATURE_USO;
	if(
		(vdev->features&BIT(VIRTIO_NET_F_CTRL_GUEST_OFFLOADS))&&
		(net->guest_offloads_capable&VNET_GUEST_GRO_FEATURES)
	)dev->hw_features|=NETDEV_FEATURE_GRO_HW;
	dev->features=dev->hw_features|NETDEV_FEATURE_RX_CHECKSUM;
	if(net->guest_gso)dev->features|=NETDEV_FEATURE_GRO_HW;
	if(dev->features&(NETDEV_FEATURE_TSO4|NETDEV_FEATURE_TSO6|NETDEV_FEATURE_USO)){
		dev->gso_max_size=VNET_GSO_MAX_SIZE;
		dev->gso_max_segments=NETDEV_GSO_SOFTWARE_MAX_SEGMENTS;
	}
	if((r=netdev_set_address(dev,mac,ETH_ALEN))!=0)goto fail_dev;
	dev->mtu=mtu;
	if((r=netdev_register(dev))!=0)goto fail_dev;
	net->netdev=dev;
	for(uint16_t i=0;i<net->pair_count;i++){
		vnet_queue_pair*pair=&net->pairs[i];
		pair->rx_worker=task_create_kernel_ex("virtio-net-rx",vnet_rx_worker,pair,TASK_PRIORITY_DEFAULT,false);
		if(unlikely(!pair->rx_worker)){
			r=errno?:ENOMEM;
			goto fail_netdev;
		}
		if(unlikely((r=task_start(pair->rx_worker))!=0)){
			task_free(pair->rx_worker);
			pair->rx_worker=NULL;
			goto fail_netdev;
		}
	}
	net->config_worker=task_create_kernel_ex(
		"virtio-net-config",vnet_config_worker,net,
		TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!net->config_worker)){
		r=errno?:ENOMEM;
		goto fail_netdev;
	}
	if(unlikely((r=task_start(net->config_worker))!=0)){
		task_free(net->config_worker);
		net->config_worker=NULL;
		goto fail_netdev;
	}
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_netdev;
	if((r=vnet_set_queue_pairs(net,net->pair_count))!=0)goto fail_netdev;
	if(
		(!(vdev->features&BIT(VIRTIO_NET_F_MAC))||invalid_configured_mac)&&
		(vdev->features&BIT(VIRTIO_NET_F_CTRL_MAC_ADDR))&&
		(r=vnet_set_mac_address(dev,mac,sizeof(mac)))!=0
	)goto fail_netdev;
	if((r=netdev_set_up(dev,true))!=0)goto fail_netdev;
	for(uint16_t i=0;i<net->pair_count;i++)virtio_queue_kick(net->pairs[i].rxq);
	log_info(
		"%s: VirtIO network device %02x:%02x:%02x:%02x:%02x:%02x with %u/%u queue pairs",
		dev->name,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5],net->pair_count,net->max_pair_count
	);
	return 0;
fail_netdev:
	/* Probe failure is not routed through virtio_unregister_device(), so
	 * quiesce transport callbacks before releasing the private state. */
	vdev->config_changed=NULL;
	__atomic_store_n(&vdev->removing,true,__ATOMIC_RELEASE);
	vnet_stop_workers(net);
	virtio_synchronize_interrupts(vdev);
	if(dev->registered)netdev_unregister(dev);
fail_dev:
	netdev_put(dev);
	net->netdev=NULL;
fail_queue:
	virtio_reset_device(vdev);
	if(net->ctrlq)virtio_queue_delete(net->ctrlq);
	vnet_free_pairs(net);
fail:
	vdev->config_changed=NULL;
	vdev->driver_data=NULL;
	free(net);
	return r;
}

static void vnet_remove(virtio_device*vdev){
	virtio_net*net=vdev?vdev->driver_data:NULL;
	if(!net)return;
	vdev->config_changed=NULL;
	vnet_stop_workers(net);
	if(net->netdev){
		if(net->netdev->registered)netdev_unregister(net->netdev);
	}
	virtio_reset_device(vdev);
	if(net->netdev){
		netdev_put(net->netdev);
		net->netdev=NULL;
	}
	if(net->ctrlq)virtio_queue_delete(net->ctrlq);
	vnet_free_pairs(net);
	vdev->driver_data=NULL;
	free(net);
}

static const virtio_device_id vnet_ids[]={
	{VIRTIO_ID_NET,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vnet_driver={
	.name="virtio-net",
	.ids=vnet_ids,
	.features=BIT(VIRTIO_NET_F_CSUM)|BIT(VIRTIO_NET_F_GUEST_CSUM)|
		BIT(VIRTIO_NET_F_CTRL_GUEST_OFFLOADS)|
		BIT(VIRTIO_NET_F_GUEST_TSO4)|BIT(VIRTIO_NET_F_GUEST_TSO6)|
		BIT(VIRTIO_NET_F_GUEST_ECN)|
		BIT(VIRTIO_NET_F_HOST_TSO4)|BIT(VIRTIO_NET_F_HOST_TSO6)|
		BIT(VIRTIO_NET_F_HOST_ECN)|
		BIT(VIRTIO_NET_F_MAC)|BIT(VIRTIO_NET_F_MTU)|BIT(VIRTIO_NET_F_MRG_RXBUF)|
		BIT(VIRTIO_NET_F_STATUS)|BIT(VIRTIO_NET_F_CTRL_VQ)|BIT(VIRTIO_NET_F_CTRL_RX)|
		BIT(VIRTIO_NET_F_CTRL_VLAN)|
		BIT(VIRTIO_NET_F_GUEST_ANNOUNCE)|BIT(VIRTIO_NET_F_MQ)|
		BIT(VIRTIO_NET_F_CTRL_MAC_ADDR)|BIT(VIRTIO_NET_F_HASH_REPORT)|
		BIT(VIRTIO_NET_F_GUEST_USO4)|BIT(VIRTIO_NET_F_GUEST_USO6)|BIT(VIRTIO_NET_F_HOST_USO)|
		BIT(VIRTIO_NET_F_GUEST_HDRLEN)|BIT(VIRTIO_NET_F_RSS)|
		BIT(VIRTIO_NET_F_SPEED_DUPLEX)|
		BIT(VNET_F_ANY_LAYOUT),
	.probe=vnet_probe,
	.remove=vnet_remove,
};

static void vnet_register(void){
	int r=virtio_register_driver(&vnet_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-net: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vnet_register);
