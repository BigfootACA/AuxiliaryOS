/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * QEMU Rocker switch PCI frontend adapted from Linux rocker_main.c.
 */

#define TAG "rocker"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/task/task-api.h>
#include"rocker-private.h"

int rocker_prepare_rx_desc(rocker_port*port,uint32_t index){
	rocker_ring*ring=&port->rx_ring;
	rocker_tlv_cursor cursor;
	uint64_t address;
	uint16_t max_length;
	if(unlikely(index>=ring->size||!ring->packets))RET(EINVAL);
	rocker_ring_prepare(ring,index);
	address=ring->packets_dma+index*ring->packet_size;
	max_length=(uint16_t)MIN(ring->packet_size,UINT16_MAX);
	cursor=(rocker_tlv_cursor){
		.data=ring->data+index*ring->data_size,
		.length=0,
		.capacity=ring->data_size,
	};
	if(rocker_tlv_put(&cursor,ROCKER_TLV_RX_FRAG_ADDR,&address,sizeof(address)))RET(EMSGSIZE);
	if(rocker_tlv_put(&cursor,ROCKER_TLV_RX_FRAG_MAX_LEN,&max_length,sizeof(max_length)))RET(EMSGSIZE);
	ring->desc[index].tlv_size=(uint16_t)cursor.length;
	return 0;
}

static int rocker_port_open(net_device*dev){
	rocker_port*port=*(rocker_port**)netdev_priv(dev);
	rocker*owner;
	uint64_t enabled;
	int r;
	if(unlikely(!port||!(owner=port->owner)))RET(ENODEV);
	if(port->running)return 0;
	r=rocker_ring_create(
		owner,&port->tx_ring,ROCKER_DMA_RING_TX(port->number),
		ROCKER_DMA_RING_PORT_SIZE,ROCKER_DESC_DATA_SIZE,
		ROCKER_PACKET_DATA_SIZE,false,false
	);
	if(r)goto fail;
	r=rocker_ring_create(
		owner,&port->rx_ring,ROCKER_DMA_RING_RX(port->number),
		ROCKER_DMA_RING_PORT_SIZE,ROCKER_DESC_DATA_SIZE,
		ROCKER_PACKET_DATA_SIZE,true,false
	);
	if(r)goto fail_tx;
	for(unsigned index=0;index<port->rx_ring.size-1U;index++){
		if((r=rocker_prepare_rx_desc(port,index)))goto fail_rx;
		if((r=rocker_ring_submit(&port->rx_ring,index)))goto fail_rx;
	}
	port->rx_worker_stopping=false;
	port->rx_pending_head=0;
	port->rx_pending_tail=0;
	port->rx_pending_count=0;
	if(!(port->rx_worker=task_create_kernel_ex(
		"rocker-rx",rocker_port_rx_worker,port,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;
		goto fail_rx;
	}
	if((r=task_start(port->rx_worker))!=0){
		task_free(port->rx_worker);
		port->rx_worker=NULL;
		goto fail_rx;
	}
	if((r=irq_register(port->tx_irq,rocker_port_tx_irq,port,"rocker-tx")))goto fail_rx;
	port->tx_irq_registered=true;
	if((r=irq_register(port->rx_irq,rocker_port_rx_irq,port,"rocker-rx")))goto fail_tx_irq;
	port->rx_irq_registered=true;
	irq_enable(port->tx_irq);
	irq_enable(port->rx_irq);
	spinlock_lock(&port->lock);
	port->running=true;
	spinlock_unlock(&port->lock);
	mutex_lock_uninterruptible(&owner->command_lock);
	enabled=mmio_read64(owner->mmio+ROCKER_PORT_PHYS_ENABLE);
	enabled|=UINT64_C(1)<<port->pport;
	mmio_write64(owner->mmio+ROCKER_PORT_PHYS_ENABLE,enabled);
	mutex_unlock(&owner->command_lock);
	enabled=mmio_read64(owner->mmio+ROCKER_PORT_PHYS_LINK_STATUS);
	(void)netdev_set_carrier(dev,!!(enabled&(UINT64_C(1)<<port->pport)));
	return 0;
fail_tx_irq:
	(void)irq_unregister_handler(port->tx_irq,rocker_port_tx_irq,port);
	port->tx_irq_registered=false;
fail_rx:
	if(port->rx_worker){
		spinlock_lock(&port->rx_ring.lock);
		port->rx_worker_stopping=true;
		wait_queue_wake_all(&port->rx_wait);
		spinlock_unlock(&port->rx_ring.lock);
		(void)task_join(port->rx_worker,NULL);
		port->rx_worker=NULL;
	}
	rocker_ring_destroy(&port->rx_ring);
fail_tx:
	rocker_ring_destroy(&port->tx_ring);
fail:
	port->running=false;
	return r;
}

static int rocker_port_stop(net_device*dev){
	rocker_port*port=*(rocker_port**)netdev_priv(dev);
	rocker*owner;
	uint64_t enabled;
	if(!port||!(owner=port->owner))return 0;
	spinlock_lock(&port->lock);
	port->running=false;
	spinlock_unlock(&port->lock);
	if(port->tx_irq_registered){
		irq_disable(port->tx_irq);
		(void)irq_unregister_handler(port->tx_irq,rocker_port_tx_irq,port);
		port->tx_irq_registered=false;
	}
	if(port->rx_irq_registered){
		irq_disable(port->rx_irq);
		(void)irq_unregister_handler(port->rx_irq,rocker_port_rx_irq,port);
		port->rx_irq_registered=false;
	}
	if(port->rx_worker){
		spinlock_lock(&port->rx_ring.lock);
		port->rx_worker_stopping=true;
		wait_queue_wake_all(&port->rx_wait);
		spinlock_unlock(&port->rx_ring.lock);
		(void)task_join(port->rx_worker,NULL);
		port->rx_worker=NULL;
	}
	mutex_lock_uninterruptible(&owner->command_lock);
	enabled=mmio_read64(owner->mmio+ROCKER_PORT_PHYS_ENABLE);
	enabled&=~(UINT64_C(1)<<port->pport);
	mmio_write64(owner->mmio+ROCKER_PORT_PHYS_ENABLE,enabled);
	mutex_unlock(&owner->command_lock);
	rocker_ring_destroy(&port->rx_ring);
	rocker_ring_destroy(&port->tx_ring);
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int rocker_port_start_xmit(net_device*dev,const void*packet,size_t length){
	rocker_port*port=*(rocker_port**)netdev_priv(dev);
	rocker_ring*ring;
	rocker_tlv_cursor cursor;
	size_t frags;
	size_t frag;
	uint64_t address;
	uint16_t wire_length;
	uint32_t index;
	uintn_t flags;
	int r;
	if(unlikely(!port||!packet||length<sizeof(ethernet_header)||length>dev->mtu+sizeof(ethernet_header)))RET(EINVAL);
	ring=&port->tx_ring;
	flags=spinlock_lock_irqsave(&ring->lock);
	if(!port->running){
		spinlock_unlock_irqrestore(&ring->lock,flags);
		RET(ENETDOWN);
	}
	if(rocker_ring_full(ring)){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&ring->lock,flags);
		RET(ENOSPC);
	}
	index=ring->head;
	wire_length=(uint16_t)MIN(length,UINT16_MAX);
	memcpy(ring->packets+index*ring->packet_size,packet,length);
	rocker_ring_prepare(ring,index);
	cursor=(rocker_tlv_cursor){
		.data=ring->data+index*ring->data_size,
		.length=0,
		.capacity=ring->data_size,
	};
	frags=rocker_tlv_nest_start(&cursor,ROCKER_TLV_TX_FRAGS);
	if(frags==SIZE_MAX){r=EMSGSIZE;goto fail;}
	frag=rocker_tlv_nest_start(&cursor,ROCKER_TLV_TX_FRAG);
	if(frag==SIZE_MAX){r=EMSGSIZE;goto fail_frags;}
	address=ring->packets_dma+index*ring->packet_size;
	if(rocker_tlv_put(&cursor,ROCKER_TLV_TX_FRAG_ATTR_ADDR,&address,sizeof(address)))
		{r=EMSGSIZE;goto fail_frag;}
	if(rocker_tlv_put(&cursor,ROCKER_TLV_TX_FRAG_ATTR_LEN,&wire_length,sizeof(wire_length)))
		{r=EMSGSIZE;goto fail_frag;}
	if(rocker_tlv_nest_end(&cursor,frag)||rocker_tlv_nest_end(&cursor,frags))
		{r=EMSGSIZE;goto fail;}
	ring->desc[index].tlv_size=(uint16_t)cursor.length;
	r=rocker_ring_submit(ring,index);
	if(!r&&rocker_ring_full(ring))(void)netdev_tx_stop(dev);
	spinlock_unlock_irqrestore(&ring->lock,flags);
	return r;
fail_frag:
	cursor.length=frag;
fail_frags:
	cursor.length=frags;
fail:
	spinlock_unlock_irqrestore(&ring->lock,flags);
	return r;
}

static int rocker_prepare_set_mtu(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	uint16_t command=ROCKER_CMD_TYPE_SET_PORT_SETTINGS;
	uint16_t mtu=(uint16_t)*(uint32_t*)arg;
	uint32_t pport=port->pport;
	size_t info;
	if(rocker_tlv_put(cursor,ROCKER_TLV_CMD_TYPE,&command,sizeof(command)))RET(EMSGSIZE);
	info=rocker_tlv_nest_start(cursor,ROCKER_TLV_CMD_INFO);
	if(info==SIZE_MAX)RET(EMSGSIZE);
	if(rocker_tlv_put(cursor,ROCKER_TLV_PORT_SETTINGS_PPORT,&pport,sizeof(pport)))RET(EMSGSIZE);
	if(rocker_tlv_put(cursor,ROCKER_TLV_PORT_SETTINGS_MTU,&mtu,sizeof(mtu)))RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_port_set_mtu(net_device*dev,uint32_t mtu){
	rocker_port*port=dev?*(rocker_port**)netdev_priv(dev):NULL;
	if(unlikely(!port))RET(ENODEV);
	if(mtu<68U||mtu>9000U)RET(EINVAL);
	return rocker_command(port,rocker_prepare_set_mtu,NULL,&mtu,100);
}

typedef struct rocker_settings{
	uint8_t mac[6];
	bool mac_valid;
	uint8_t mode;
	bool mode_valid;
}rocker_settings;

static int rocker_prepare_get_settings(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	uint16_t command=ROCKER_CMD_TYPE_GET_PORT_SETTINGS;
	uint32_t pport=port->pport;
	size_t info;
	(void)arg;
	if(rocker_tlv_put(cursor,ROCKER_TLV_CMD_TYPE,&command,sizeof(command)))RET(EMSGSIZE);
	info=rocker_tlv_nest_start(cursor,ROCKER_TLV_CMD_INFO);
	if(info==SIZE_MAX)RET(EMSGSIZE);
	if(rocker_tlv_put(cursor,ROCKER_TLV_PORT_SETTINGS_PPORT,&pport,sizeof(pport)))RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_process_get_settings(
	rocker_port*port,const uint8_t*data,size_t length,void*arg
){
	rocker_settings*settings=arg;
	const rocker_tlv*info;
	const rocker_tlv*mac;
	const rocker_tlv*mode;
	(void)port;
	info=rocker_tlv_find(data,length,ROCKER_TLV_CMD_INFO);
	mac=rocker_tlv_find_nested(info,ROCKER_TLV_PORT_SETTINGS_MACADDR);
	mode=rocker_tlv_find_nested(info,ROCKER_TLV_PORT_SETTINGS_MODE);
	if(!mac||rocker_tlv_payload_length(mac)!=sizeof(settings->mac)||
		!mode||rocker_tlv_payload_length(mode)!=sizeof(settings->mode))RET(EIO);
	memcpy(settings->mac,rocker_tlv_payload(mac),sizeof(settings->mac));
	settings->mac_valid=true;
	settings->mode=rocker_tlv_get_u8(mode);
	settings->mode_valid=true;
	return 0;
}

static int rocker_prepare_set_mac(
	rocker_port*port,rocker_tlv_cursor*cursor,void*arg
){
	uint16_t command=ROCKER_CMD_TYPE_SET_PORT_SETTINGS;
	uint32_t pport=port->pport;
	const uint8_t*mac=arg;
	size_t info;
	if(rocker_tlv_put(cursor,ROCKER_TLV_CMD_TYPE,&command,sizeof(command)))RET(EMSGSIZE);
	info=rocker_tlv_nest_start(cursor,ROCKER_TLV_CMD_INFO);
	if(info==SIZE_MAX)RET(EMSGSIZE);
	if(rocker_tlv_put(cursor,ROCKER_TLV_PORT_SETTINGS_PPORT,&pport,sizeof(pport)))RET(EMSGSIZE);
	if(rocker_tlv_put(cursor,ROCKER_TLV_PORT_SETTINGS_MACADDR,mac,6))RET(EMSGSIZE);
	return rocker_tlv_nest_end(cursor,info);
}

static int rocker_port_set_mac(net_device*dev,const void*address,size_t length){
	rocker_port*port=*(rocker_port**)netdev_priv(dev);
	int r;
	if(unlikely(!port||!address||length!=6||!ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	r=rocker_command(port,rocker_prepare_set_mac,NULL,(void*)address,100);
	if(r)return r;
	memcpy(dev->dev_addr,address,6);
	return 0;
}

static int rocker_port_set_rx_mode(net_device*dev,uint32_t flags){
	(void)dev;
	(void)flags;
	return 0;
}

static bool rocker_test_irq(unsigned irq,void*arg){
	rocker*owner=arg;
	uintn_t flags;
	(void)irq;
	if(unlikely(!owner))return false;
	flags=spinlock_lock_irqsave(&owner->test_lock);
	owner->test_done=true;
	wait_queue_wake_all(&owner->test_wait);
	spinlock_unlock_irqrestore(&owner->test_lock,flags);
	return true;
}

static int rocker_test_wait(rocker*owner,uint32_t control){
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&owner->test_lock);
	owner->test_done=false;
	mmio_write32(owner->mmio+ROCKER_TEST_DMA_CTRL,control);
	r=wait_queue_wait_guarded_irqsave_timeout(
		&owner->test_wait,&owner->test_lock,&flags,100
	);
	if(!owner->test_done&&r==0)r=ETIMEDOUT;
	spinlock_unlock_irqrestore(&owner->test_lock,flags);
	return r==ETIMEDOUT?EIO:r;
}

static int rocker_wait_test_irq(rocker*owner){
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&owner->test_lock);
	owner->test_done=false;
	mmio_write32(owner->mmio+ROCKER_TEST_IRQ,ROCKER_MSIX_VEC_TEST);
	r=wait_queue_wait_guarded_irqsave_timeout(
		&owner->test_wait,&owner->test_lock,&flags,100
	);
	if(!owner->test_done&&r==0)r=ETIMEDOUT;
	spinlock_unlock_irqrestore(&owner->test_lock,flags);
	return r==ETIMEDOUT?EIO:r;
}

static int rocker_basic_hw_test(rocker*owner){
	uint32_t value32=UINT32_C(0x13579bdf);
	uint64_t value64=UINT64_C(0x0123456789abcdef);
	uint8_t*buffer;
	dma_addr_t dma;
	int r;
	mmio_write32(owner->mmio+ROCKER_TEST_REG,value32);
	if(mmio_read32(owner->mmio+ROCKER_TEST_REG)!=value32*2U)RET(EIO);
	mmio_write64(owner->mmio+ROCKER_TEST_REG64,value64);
	if(mmio_read64(owner->mmio+ROCKER_TEST_REG64)!=value64*2U)RET(EIO);
	if((r=rocker_wait_test_irq(owner)))return r;
	buffer=dma_alloc_coherent(
		owner->dma_dev,ROCKER_TEST_DMA_SIZE_BYTES,&dma
	);
	if(!buffer)RET(ENOMEM);
	mmio_write64(owner->mmio+ROCKER_TEST_DMA_ADDR,dma);
	mmio_write32(
		owner->mmio+ROCKER_TEST_DMA_SIZE,ROCKER_TEST_DMA_SIZE_BYTES
	);
	memzero(buffer,ROCKER_TEST_DMA_SIZE_BYTES);
	if((r=rocker_test_wait(owner,ROCKER_TEST_DMA_CTRL_CLEAR)))goto out;
	for(size_t index=0;index<ROCKER_TEST_DMA_SIZE_BYTES;index++)
		if(buffer[index]){r=EIO;goto out;}
	memset(buffer,ROCKER_TEST_DMA_FILL_PATTERN,ROCKER_TEST_DMA_SIZE_BYTES);
	if((r=rocker_test_wait(owner,ROCKER_TEST_DMA_CTRL_FILL)))goto out;
	for(size_t index=0;index<ROCKER_TEST_DMA_SIZE_BYTES;index++)
		if(buffer[index]!=ROCKER_TEST_DMA_FILL_PATTERN){r=EIO;goto out;}
	for(size_t index=0;index<ROCKER_TEST_DMA_SIZE_BYTES;index++)
		buffer[index]=(uint8_t)(index*13U+7U);
	if((r=rocker_test_wait(owner,ROCKER_TEST_DMA_CTRL_INVERT)))goto out;
	for(size_t index=0;index<ROCKER_TEST_DMA_SIZE_BYTES;index++)
		if(buffer[index]!=(uint8_t)~(uint8_t)(index*13U+7U)){r=EIO;goto out;}
	r=0;
out:
	dma_free_coherent(owner->dma_dev,ROCKER_TEST_DMA_SIZE_BYTES,buffer,dma);
	return r;
}

static const net_device_ops rocker_netdev_ops={
	.open=rocker_port_open,
	.stop=rocker_port_stop,
	.start_xmit=rocker_port_start_xmit,
	.set_mtu=rocker_port_set_mtu,
	.set_mac_address=rocker_port_set_mac,
	.set_rx_mode=rocker_port_set_rx_mode,
};

static int rocker_create_port(rocker*owner,unsigned number){
	rocker_port*port;
	net_device*dev;
	rocker_settings settings={0};
	int r;
	if(!(port=zalloc(sizeof(*port))))RET(ENOMEM);
	port->owner=owner;
	port->number=number;
	port->pport=number+1U;
	port->tx_irq=owner->irqs[ROCKER_MSIX_VEC_TX(number)];
	port->rx_irq=owner->irqs[ROCKER_MSIX_VEC_RX(number)];
	spinlock_init(&port->lock);
	port->rx_wait=(wait_queue)wait_queue_initiator("rocker-rx");
	dev=netdev_alloc(sizeof(rocker_port*),"swp%d",&rocker_netdev_ops);
	if(!dev){r=errno?:ENOMEM;goto fail_port;}
	*(rocker_port**)netdev_priv(dev)=port;
	port->netdev=dev;
	dev->parent=owner->dma_dev;
	dev->type=ARPHRD_ETHER;
	dev->addr_len=6;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	dev->mtu=1500;
	r=rocker_command(port,rocker_prepare_get_settings,rocker_process_get_settings,&settings,100);
	if(r||!settings.mac_valid||!settings.mode_valid){r=r?:EIO;goto fail_dev;}
	if(settings.mode!=ROCKER_PORT_MODE_OF_DPA){r=ENOTSUP;goto fail_dev;}
	memcpy(dev->dev_addr,settings.mac,6);
	if((r=netdev_register(dev)))goto fail_dev;
	if((r=rocker_ofdpa_port_init(port)))goto fail_registered;
	owner->ports[number]=port;
	return 0;
fail_registered:
	(void)netdev_unregister(dev);
fail_dev:
	port->netdev=NULL;
	netdev_put(dev);
fail_port:
	free(port);
	return r;
}

static void rocker_destroy_ports(rocker*owner){
	for(unsigned index=owner->port_count;index;index--){
		rocker_port*port=owner->ports[index-1];
		if(!port)continue;
		owner->ports[index-1]=NULL;
		if(port->netdev){
			(void)netdev_unregister(port->netdev);
			rocker_ofdpa_port_fini(port);
			netdev_put(port->netdev);
		}
		free(port);
	}
}

static int rocker_init_event_ring(rocker*owner){
	int r=rocker_ring_create(
		owner,&owner->event_ring,ROCKER_DMA_RING_EVENT,
		ROCKER_DMA_RING_EVENT_SIZE,ROCKER_DESC_DATA_SIZE,0,true,false
	);
	if(r)return r;
	for(unsigned index=0;index<owner->event_ring.size-1U;index++){
		rocker_ring_prepare(&owner->event_ring,index);
		if((r=rocker_ring_submit(&owner->event_ring,index))){
			rocker_ring_destroy(&owner->event_ring);
			return r;
		}
	}
	return 0;
}

static void rocker_stop_event_irq(rocker*owner){
	if(!owner->event_irq_registered)return;
	irq_disable(owner->irqs[ROCKER_MSIX_VEC_EVENT]);
	(void)irq_unregister_handler(
		owner->irqs[ROCKER_MSIX_VEC_EVENT],rocker_event_irq,owner
	);
	owner->event_irq_registered=false;
}

static void rocker_stop_event_worker(rocker*owner){
	uintn_t flags;
	if(!owner||!owner->event_worker)return;
	flags=spinlock_lock_irqsave(&owner->event_ring.lock);
	owner->event_worker_stopping=true;
	wait_queue_wake_all(&owner->event_wait);
	spinlock_unlock_irqrestore(&owner->event_ring.lock,flags);
	(void)task_join(owner->event_worker,NULL);
	owner->event_worker=NULL;
}

static int rocker_probe(pci_dev*pdev,const struct pci_device_id*id){
	rocker*owner;
	int count;
	int r;
	(void)id;
	if(unlikely(!pdev||!irq_is_ready()))RET(EPROBE_DEFER);
	if(!(owner=zalloc(sizeof(*owner))))RET(ENOMEM);
	owner->pdev=pdev;
	owner->dma_dev=pci_dma_device(pdev);
	mutex_init(&owner->command_lock,"rocker-command");
	spinlock_init(&owner->test_lock);
	owner->test_wait=(wait_queue)wait_queue_initiator("rocker-test");
	owner->event_wait=(wait_queue)wait_queue_initiator("rocker-event");
	if((r=pci_enable_device(pdev)))goto fail_owner;
	if(!(pdev->resource[0].flags&PCI_RESOURCE_MEM)||
		pci_resource_len(pdev,0)<ROCKER_PCI_BAR0_SIZE){
		r=ENODEV;
		goto fail_device;
	}
	if(!(owner->mmio=pci_iomap(pdev,0))){r=ENODEV;goto fail_device;}
	if((r=dma_set_mask_and_coherent(owner->dma_dev,UINT64_MAX)))goto fail_device;
	pci_set_master(pdev);
	owner->port_count=mmio_read32(owner->mmio+ROCKER_PORT_PHYS_COUNT);
	if(!owner->port_count||owner->port_count>ROCKER_MAX_PORTS){r=ENODEV;goto fail_device;}
	mmio_write32(owner->mmio+ROCKER_CONTROL,ROCKER_CONTROL_RESET);
	owner->vector_count=ROCKER_MSIX_VEC_COUNT(owner->port_count);
	count=pci_alloc_irq_vectors(
		pdev,owner->vector_count,owner->vector_count,PCI_IRQ_MSIX
	);
	if(count!=((int)owner->vector_count)){r=count<0?-count:ENOSPC;goto fail_device;}
	owner->irqs=zalloc(owner->vector_count*sizeof(*owner->irqs));
	if(!owner->irqs){r=ENOMEM;goto fail_vectors;}
	for(unsigned index=0;index<owner->vector_count;index++){
		int irq=pci_irq_vector(pdev,index);
		if(irq<0){r=-irq;goto fail_irqs;}
		owner->irqs[index]=(unsigned)irq;
	}
	if((r=irq_register(
		owner->irqs[ROCKER_MSIX_VEC_TEST],rocker_test_irq,owner,"rocker-test"
	)))goto fail_test_irq;
	owner->test_irq_registered=true;
	irq_enable(owner->irqs[ROCKER_MSIX_VEC_TEST]);
	if((r=rocker_basic_hw_test(owner)))goto fail_test_irq;
	if((r=rocker_ring_create(
		owner,&owner->cmd_ring,ROCKER_DMA_RING_CMD,ROCKER_DMA_RING_CMD_SIZE,
		ROCKER_DESC_DATA_SIZE,0,false,true
	)))goto fail_test_irq;
	if((r=irq_register(owner->irqs[ROCKER_MSIX_VEC_CMD],rocker_command_irq,owner,"rocker-cmd")))goto fail_cmd_ring;
	owner->command_irq_registered=true;
	irq_enable(owner->irqs[ROCKER_MSIX_VEC_CMD]);
	if((r=rocker_init_event_ring(owner)))goto fail_event_ring;
	if(!(owner->event_worker=task_create_kernel_ex(
		"rocker-event",rocker_event_worker,owner,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;
		goto fail_event_ring;
	}
	if((r=task_start(owner->event_worker))!=0){
		task_free(owner->event_worker);
		owner->event_worker=NULL;
		goto fail_event_ring;
	}
	if((r=irq_register(owner->irqs[ROCKER_MSIX_VEC_EVENT],rocker_event_irq,owner,"rocker-event")))goto fail_event_ring;
	owner->event_irq_registered=true;
	irq_enable(owner->irqs[ROCKER_MSIX_VEC_EVENT]);
	owner->ports=zalloc(owner->port_count*sizeof(*owner->ports));
	if(!owner->ports){r=ENOMEM;goto fail_event_irq;}
	for(unsigned index=0;index<owner->port_count;index++)
		if((r=rocker_create_port(owner,index)))goto fail_ports;
	pci_set_drvdata(pdev,owner);
	log_info("rocker: switch id 0x%llx with %u ports",
		(unsigned long long)mmio_read64(owner->mmio+ROCKER_SWITCH_ID),owner->port_count);
	return 0;
fail_ports:
	rocker_stop_event_irq(owner);
	rocker_stop_event_worker(owner);
	rocker_destroy_ports(owner);
	free(owner->ports);
	owner->ports=NULL;
fail_event_irq:
	rocker_stop_event_irq(owner);
fail_event_ring:
	rocker_stop_event_worker(owner);
	rocker_ring_destroy(&owner->event_ring);
fail_cmd_irq:
	irq_disable(owner->irqs[ROCKER_MSIX_VEC_CMD]);
	(void)irq_unregister_handler(owner->irqs[ROCKER_MSIX_VEC_CMD],rocker_command_irq,owner);
	owner->command_irq_registered=false;
fail_cmd_ring:
	rocker_ring_destroy(&owner->cmd_ring);
fail_test_irq:
	if(owner->test_irq_registered){
		irq_disable(owner->irqs[ROCKER_MSIX_VEC_TEST]);
		(void)irq_unregister_handler(
			owner->irqs[ROCKER_MSIX_VEC_TEST],rocker_test_irq,owner
		);
		owner->test_irq_registered=false;
	}
fail_irqs:
	free(owner->irqs);
	owner->irqs=NULL;
fail_vectors:
	pci_free_irq_vectors(pdev);
fail_device:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail_owner:
	free(owner);
	return r;
}

static int rocker_quiesce(pci_dev*pdev){
	rocker*owner=pci_get_drvdata(pdev);
	if(!owner)return 0;
	for(unsigned index=0;index<owner->port_count;index++)
		if(owner->ports[index]&&owner->ports[index]->running)return EBUSY;
	return 0;
}

static void rocker_remove(pci_dev*pdev){
	rocker*owner=pci_get_drvdata(pdev);
	if(!owner)return;
	pci_set_drvdata(pdev,NULL);
	rocker_stop_event_irq(owner);
	rocker_stop_event_worker(owner);
	rocker_destroy_ports(owner);
	mmio_write32(owner->mmio+ROCKER_CONTROL,ROCKER_CONTROL_RESET);
	if(owner->ports)free(owner->ports);
	if(owner->command_irq_registered)
		irq_disable(owner->irqs[ROCKER_MSIX_VEC_CMD]);
	if(owner->command_irq_registered)
		(void)irq_unregister_handler(owner->irqs[ROCKER_MSIX_VEC_CMD],rocker_command_irq,owner);
	rocker_ring_destroy(&owner->event_ring);
	rocker_ring_destroy(&owner->cmd_ring);
	if(owner->test_irq_registered){
		irq_disable(owner->irqs[ROCKER_MSIX_VEC_TEST]);
		(void)irq_unregister_handler(
			owner->irqs[ROCKER_MSIX_VEC_TEST],rocker_test_irq,owner
		);
	}
	if(owner->irqs)free(owner->irqs);
	pci_free_irq_vectors(pdev);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	free(owner);
}

static const struct pci_device_id rocker_pci_ids[]={
	{.vendor=ROCKER_PCI_VENDOR_ID,.device=ROCKER_PCI_DEVICE_ID,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static pci_driver rocker_driver={
	.name="rocker",
	.id_table=rocker_pci_ids,
	.probe=rocker_probe,
	.quiesce=rocker_quiesce,
	.remove=rocker_remove,
};

REGISTER_PCI_DRIVER(rocker_driver);
