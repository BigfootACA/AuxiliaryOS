/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Realtek RTL-8129/8139 netdevice and PCI driver registration. */

#define TAG "rtl8139"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<net/if_arp.h>
#include<kernel/soc/dma.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<platform.h>
#include"rtl8139.h"

static rtl8139_private*rtl8139_from_netdev(net_device*dev){
	return dev?*(rtl8139_private**)netdev_priv(dev):NULL;
}

static int rtl8139_open(net_device*dev){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	int r;
	if(unlikely(!p))RET(ENODEV);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))return 0;
	if((r=rtl8139_alloc_buffers(p))!=0)return r;
	pci_set_master(p->pdev);
	if((r=rtl8139_hw_start(p))!=0)goto buffers;
	p->pending=0;
	p->worker_stopping=false;
	if(!(p->worker=task_create_kernel_ex(
		"rtl8139-rx",rtl8139_worker,p,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;
		goto hardware;
	}
	if((r=task_start(p->worker))!=0){
		task_free(p->worker);
		p->worker=NULL;
		goto hardware;
	}
	if((r=irq_register(p->irq,rtl8139_interrupt,p,"rtl8139"))!=0)goto worker;
	p->irq_registered=true;
	__atomic_store_n(&p->running,true,__ATOMIC_RELEASE);
	(void)rtl8139_read16(p,RTL8139_INTR_STATUS);
	irq_enable(p->irq);
	rtl8139_write16(p,RTL8139_INTR_MASK,RTL8139_INT_MASK);
	rtl8139_update_link(p);
	return 0;
worker:
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		p->worker_stopping=true;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	(void)task_join(p->worker,NULL);
	p->worker=NULL;
hardware:
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	rtl8139_write8(p,RTL8139_CHIP_CMD,0);
buffers:
	{
		int qr=rtl8139_quiesce_dma(p);
		if(qr)return qr;
		rtl8139_free_buffers(p);
	}
	return r;
}

static int rtl8139_stop(net_device*dev){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	uintn_t flags;
	bool recovering;
	bool stopped;
	int r;
	if(!p)return 0;
	flags=spinlock_lock_irqsave(&p->lock);
	stopped=!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)&&!p->recovering;
	stopped=stopped&&!p->worker&&!p->irq_registered&&!p->rx_ring&&!p->tx_buffers;
	if(stopped){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return 0;
	}
	recovering=p->recovering;
	if(!recovering){
		rtl8139_write16(p,RTL8139_INTR_MASK,0);
		rtl8139_write8(p,RTL8139_CHIP_CMD,0);
		rtl8139_flush(p);
	}
	__atomic_store_n(&p->running,false,__ATOMIC_RELEASE);
	p->worker_stopping=true;
	p->pending=0;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->irq_registered){
		(void)irq_unregister_handler(p->irq,rtl8139_interrupt,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->worker)(void)task_join(p->worker,NULL);
	p->worker=NULL;
	rtl8139_write16(p,RTL8139_INTR_MASK,0);
	rtl8139_write8(p,RTL8139_CHIP_CMD,0);
	rtl8139_flush(p);
	p->recovering=false;
	if((r=rtl8139_quiesce_dma(p))!=0){
		log_error(
			"%s: DMA could not be quiesced; retaining buffers",p->netdev->name
		);
		return r;
	}
	rtl8139_free_buffers(p);
	p->link_up=false;
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int rtl8139_start_xmit(net_device*dev,const void*packet,size_t length){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	unsigned index;
	uint8_t*buffer;
	uintn_t flags;
	bool invalid;
	size_t wire_length=length<60?60:length;
	invalid=!p||!packet||length<RTL8139_ETH_HLEN;
	invalid=invalid||length>dev->mtu+RTL8139_ETH_HLEN||length>RTL8139_TX_BUFFER_SIZE;
	if(unlikely(invalid))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENETDOWN);
	}
	rtl8139_tx_reclaim_locked(p);
	if(p->tx_used>=RTL8139_TX_SLOTS){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENOSPC);
	}
	index=p->tx_next;
	buffer=p->tx_buffers+index*RTL8139_TX_BUFFER_SIZE;
	memzero(buffer,wire_length);
	memcpy(buffer,packet,length);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_dma+index*RTL8139_TX_BUFFER_SIZE,wire_length,DMA_TO_DEVICE
	);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	rtl8139_write32(
		p,RTL8139_TX_STATUS0+index*4,p->tx_threshold|(uint32_t)wire_length
	);
	p->tx_next=(index+1)%RTL8139_TX_SLOTS;
	p->tx_used++;
	if(p->tx_used>=RTL8139_TX_SLOTS)(void)netdev_tx_stop(dev);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int rtl8139_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=RTL8139_MIN_MTU&&mtu<=RTL8139_MAX_MTU?0:EINVAL;
}

static int rtl8139_set_mac(net_device*dev,const void*address,size_t length){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p||!address||length!=6||!ethernet_address_valid(address)))
		RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))rtl8139_program_mac(p,address);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int rtl8139_set_rx_mode(net_device*dev,uint32_t mode){
	rtl8139_private*p=rtl8139_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))
		rtl8139_write32(p,RTL8139_RX_CONFIG,rtl8139_rx_mode(p,mode));
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static const net_device_ops rtl8139_netdev_ops={
	.open=rtl8139_open,
	.stop=rtl8139_stop,
	.start_xmit=rtl8139_start_xmit,
	.set_mtu=rtl8139_set_mtu,
	.set_mac_address=rtl8139_set_mac,
	.set_rx_mode=rtl8139_set_rx_mode,
};

#define RTL8139_PCI_ID(_vendor,_device) {\
	.vendor=(_vendor),\
	.device=(_device),\
	.subvendor=PCI_ANY_ID,\
	.subdevice=PCI_ANY_ID\
}

static const struct pci_device_id rtl8139_pci_ids[]={
	RTL8139_PCI_ID(RTL8139_VENDOR_REALTEK,0x8139),
	RTL8139_PCI_ID(RTL8139_VENDOR_REALTEK,0x8138),
	RTL8139_PCI_ID(0x1113,0x1211),
	RTL8139_PCI_ID(0x1500,0x1360),
	RTL8139_PCI_ID(0x4033,0x1360),
	RTL8139_PCI_ID(0x1186,0x1300),
	RTL8139_PCI_ID(0x1186,0x1340),
	RTL8139_PCI_ID(0x13d1,0xab06),
	RTL8139_PCI_ID(0x1259,0xa117),
	RTL8139_PCI_ID(0x1259,0xa11e),
	RTL8139_PCI_ID(0x14ea,0xab06),
	RTL8139_PCI_ID(0x14ea,0xab07),
	RTL8139_PCI_ID(0x11db,0x1234),
	RTL8139_PCI_ID(0x1432,0x9130),
	RTL8139_PCI_ID(0x02ac,0x1012),
	RTL8139_PCI_ID(0x018a,0x0106),
	RTL8139_PCI_ID(0x126c,0x1211),
	RTL8139_PCI_ID(0x1743,0x8139),
	RTL8139_PCI_ID(0x021b,0x8139),
	RTL8139_PCI_ID(0x16ec,0xab06),
	{},
};

static int rtl8139_find_bar(pci_dev*pdev,unsigned*bar){
	for(unsigned i=0;i<PCI_NUM_BARS;i++){
		if((pdev->resource[i].flags&PCI_RESOURCE_MEM)&&pci_resource_len(pdev,i)>=RTL8139_MMIO_MIN){
			*bar=i;
			return 0;
		}
	}
	RET(ENODEV);
}

static int rtl8139_probe(pci_dev*pdev,const struct pci_device_id*id){
	rtl8139_private*p=NULL;
	net_device*netdev=NULL;
	uint8_t mac[6];
	int count,r;
	(void)id;
	if(unlikely(!pdev||!irq_is_ready()))RET(EPROBE_DEFER);
	if(!(p=zalloc(sizeof(*p))))RET(ENOMEM);
	p->pdev=pdev;
	p->irq=-1;
	spinlock_init(&p->lock);
	p->worker_wait=(wait_queue)wait_queue_initiator("rtl8139-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if((r=rtl8139_find_bar(pdev,&p->bar))!=0)goto disable;
	p->mmio=pci_iomap(pdev,p->bar);
	if(!p->mmio){
		r=ENODEV;
		goto disable;
	}
	p->mmio_size=pci_resource_len(pdev,p->bar);
	rtl8139_write8(p,RTL8139_HLT_CLK,'R');
	rtl8139_write8(
		p,RTL8139_CONFIG1,rtl8139_read8(p,RTL8139_CONFIG1)&~0x03U
	);
	if(rtl8139_read32(p,RTL8139_TX_CONFIG)==UINT32_MAX){
		r=EIO;
		goto disable;
	}
	p->dma_dev=pci_dma_device(pdev);
	for(unsigned i=0;i<6;i++)mac[i]=rtl8139_read8(p,RTL8139_MAC0+i);
	if(!ethernet_address_valid(mac)){
		r=EADDRNOTAVAIL;
		goto disable;
	}
	pci_set_master(pdev);
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){
		r=count?:ENOSPC;
		goto disable;
	}
	p->vectors_allocated=true;
	if((r=pci_irq_vector(pdev,0))<0){
		r=-r;
		goto vectors;
	}
	p->irq=(unsigned)r;
	netdev=netdev_alloc(
		sizeof(rtl8139_private*),"eth%d",&rtl8139_netdev_ops
	);
	if(!netdev){
		r=ENOMEM;
		goto vectors;
	}
	*(rtl8139_private**)netdev_priv(netdev)=p;
	netdev->parent=p->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=RTL8139_MAX_MTU;
	netdev->tx_queue_len=RTL8139_TX_SLOTS;
	p->netdev=netdev;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0)goto netdev;
	if((r=netdev_register(netdev))!=0)goto netdev;
	pci_set_drvdata(pdev,p);
	(void)netdev_set_carrier(netdev,false);
	if((r=netdev_set_up(netdev,true))!=0)goto registered;
	log_info(
		"%s: RTL8139 at BAR%u=%p irq %d, %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,p->bar,p->mmio,p->irq,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]
	);
	return 0;
registered:
	if(p->rx_ring||p->tx_buffers){
		log_error("%s: retaining failed-open DMA ownership",pdev->name);
		return 0;
	}
	pci_set_drvdata(pdev,NULL);
	(void)netdev_unregister(netdev);
netdev:
	p->netdev=NULL;
	netdev_put(netdev);
vectors:
	pci_free_irq_vectors(pdev);
	p->vectors_allocated=false;
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(p);
	return r;
}

static int rtl8139_pci_quiesce(pci_dev*pdev){
	rtl8139_private*p=pci_get_drvdata(pdev);
	int r;
	if(!p)return 0;
	if(p->netdev&&p->netdev->registered&&(r=netdev_set_up(p->netdev,false))!=0)return r;
	if((r=rtl8139_quiesce_dma(p))!=0)return r;
	if(p->rx_ring||p->tx_buffers)rtl8139_free_buffers(p);
	return 0;
}

static void rtl8139_remove(pci_dev*pdev){
	rtl8139_private*p=pci_get_drvdata(pdev);
	if(!p)return;
	__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
	if(p->netdev&&p->netdev->registered)(void)netdev_unregister(p->netdev);
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->vectors_allocated)pci_free_irq_vectors(pdev);
	WARN_ON(p->rx_ring||p->tx_buffers);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(p->netdev)netdev_put(p->netdev);
	free(p);
}

static pci_driver rtl8139_driver={
	.name="rtl8139",
	.id_table=rtl8139_pci_ids,
	.probe=rtl8139_probe,
	.quiesce=rtl8139_pci_quiesce,
	.remove=rtl8139_remove,
};

REGISTER_PCI_DRIVER(rtl8139_driver);
#ifdef MODULE
MODULE_DEVICE_TABLE(pci,rtl8139_pci_ids);
#endif
