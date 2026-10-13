/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Realtek RTL-810x/811x/816x netdevice and PCI driver registration. */

#define TAG "r8169"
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
#include"r8169.h"

static bool r8169_interrupt(unsigned irq,void*arg){
	r8169_private*p=arg;
	uint16_t status;
	bool running;
	(void)irq;
	if(unlikely(!p))return false;
	__atomic_add_fetch(&p->irq_active,1,__ATOMIC_ACQUIRE);
	running=__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&p->removing,__ATOMIC_ACQUIRE);
	if(!running){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	status=r8169_read16(p,R8169_INTR_STATUS)&R8169_INT_MASK;
	if(!status||status==UINT16_MAX){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	r8169_write16(p,R8169_INTR_MASK,0);
	r8169_write16(p,R8169_INTR_STATUS,status);
	{
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		p->pending|=status;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

static r8169_private*r8169_from_netdev(net_device*dev){
	return dev?*(r8169_private**)netdev_priv(dev):NULL;
}

static int r8169_open(net_device*dev){
	r8169_private*p=r8169_from_netdev(dev);
	int r;
	if(unlikely(!p))RET(ENODEV);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))return 0;
	if(p->rx_desc||p->tx_desc||p->rx_buffers||p->tx_buffers)RET(EBUSY);
	if((r=r8169_alloc_rings(p))!=0)return r;
	r8169_init_rings(p);
	pci_set_master(p->pdev);
	if((r=r8169_hw_start(p))!=0)goto rings;
	p->pending=0;
	p->worker_stopping=false;
	if(!(p->worker=task_create_kernel_ex(
		"r8169-rx",r8169_worker,p,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;
		goto hardware;
	}
	if((r=task_start(p->worker))!=0){
		task_free(p->worker);
		p->worker=NULL;
		goto hardware;
	}
	if((r=irq_register(p->irq,r8169_interrupt,p,"r8169"))!=0)goto worker;
	p->irq_registered=true;
	__atomic_store_n(&p->running,true,__ATOMIC_RELEASE);
	(void)r8169_read16(p,R8169_INTR_STATUS);
	irq_enable(p->irq);
	r8169_write16(p,R8169_INTR_MASK,R8169_INT_MASK);
	r8169_update_link(p);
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
	r8169_write16(p,R8169_INTR_MASK,0);
	r8169_write8(p,R8169_CHIP_CMD,0);
rings:
	{
		bool dma_safe=false;
		int qr=r8169_quiesce_dma(p,&dma_safe);
		if(dma_safe)r8169_free_rings(p);
		else log_error(
			"%s: DMA could not be quiesced; retaining rings",p->netdev?p->netdev->name:p->pdev->name
		);
		if(!r)r=qr;
	}
	return r;
}

static int r8169_stop(net_device*dev){
	r8169_private*p=r8169_from_netdev(dev);
	uintn_t flags;
	bool dma_safe=false;
	int r;
	if(!p||!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))return 0;
	flags=spinlock_lock_irqsave(&p->lock);
	r8169_write16(p,R8169_INTR_MASK,0);
	__atomic_store_n(&p->running,false,__ATOMIC_RELEASE);
	r8169_write8(p,R8169_CHIP_CMD,R8169_CMD_STOP_REQ);
	p->worker_stopping=true;
	p->pending=0;
	wait_queue_wake_all(&p->worker_wait);
	r8169_flush(p);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->irq_registered){
		(void)irq_unregister_handler(p->irq,r8169_interrupt,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->worker)(void)task_join(p->worker,NULL);
	p->worker=NULL;
	r=r8169_quiesce_dma(p,&dma_safe);
	if(dma_safe)r8169_free_rings(p);
	else log_error(
		"%s: DMA could not be quiesced; retaining rings",p->netdev->name
	);
	p->link_up=false;
	(void)netdev_set_carrier(dev,false);
	return r;
}

static int r8169_start_xmit(net_device*dev,const void*packet,size_t length){
	r8169_private*p=r8169_from_netdev(dev);
	r8169_desc*d;
	unsigned index;
	uint8_t*buffer;
	uintn_t flags;
	bool invalid;
	size_t wire_length=length<60?60:length;
	invalid=!p||!packet||length<R8169_ETH_HLEN;
	invalid=invalid||length>dev->mtu+R8169_ETH_HLEN||wire_length>R8169_BUFFER_SIZE;
	if(unlikely(invalid))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENETDOWN);
	}
	r8169_tx_reclaim_locked(p);
	if(p->tx_used>=R8169_TX_RING_SIZE-1){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENOSPC);
	}
	index=p->tx_next;
	d=&p->tx_desc[index];
	buffer=p->tx_buffers+index*R8169_BUFFER_SIZE;
	memzero(buffer,wire_length);
	memcpy(buffer,packet,length);
	dma_sync_single_for_device(
		p->dma_dev,p->tx_buffers_dma+index*R8169_BUFFER_SIZE,wire_length,DMA_TO_DEVICE
	);
	d->address=p->tx_buffers_dma+index*R8169_BUFFER_SIZE;
	d->opts2=0;
	d->opts1=R8169_DESC_OWN|R8169_DESC_FIRST|R8169_DESC_LAST|
		(index==R8169_TX_RING_SIZE-1?R8169_DESC_RING_END:0)|(uint32_t)wire_length;
	dma_sync_single_for_device(
		p->dma_dev,p->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL
	);
	__atomic_thread_fence(__ATOMIC_RELEASE);
	p->tx_next=(index+1)%R8169_TX_RING_SIZE;
	p->tx_used++;
	if(p->tx_used>=R8169_TX_RING_SIZE-1)(void)netdev_tx_stop(dev);
	r8169_write8(p,R8169_TX_POLL,R8169_TX_POLL_NPQ);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int r8169_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=R8169_MIN_MTU&&mtu<=R8169_MAX_MTU?0:EINVAL;
}

static int r8169_set_mac(net_device*dev,const void*address,size_t length){
	r8169_private*p=r8169_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p||!address||length!=6||!ethernet_address_valid(address)))
		RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))r8169_program_mac(p,address);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int r8169_set_rx_mode(net_device*dev,uint32_t mode){
	r8169_private*p=r8169_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->running,__ATOMIC_ACQUIRE))
		r8169_write32(p,R8169_RX_CONFIG,r8169_rx_mode(mode));
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static const net_device_ops r8169_netdev_ops={
	.open=r8169_open,
	.stop=r8169_stop,
	.start_xmit=r8169_start_xmit,
	.set_mtu=r8169_set_mtu,
	.set_mac_address=r8169_set_mac,
	.set_rx_mode=r8169_set_rx_mode,
};

#define R8169_PCI_ID(_vendor,_device) {\
	.vendor=(_vendor),\
	.device=(_device),\
	.subvendor=PCI_ANY_ID,\
	.subdevice=PCI_ANY_ID\
}

static const struct pci_device_id r8169_pci_ids[]={
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8129),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8136),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8161),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8162),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8167),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8168),
	R8169_PCI_ID(R8169_VENDOR_REALTEK,0x8169),
	R8169_PCI_ID(0x1186,0x4300),
	R8169_PCI_ID(0x1186,0x4302),
	R8169_PCI_ID(0x1259,0xc107),
	R8169_PCI_ID(0x16ec,0x0116),
	{},
};

static int r8169_find_bar(pci_dev*pdev,unsigned*bar){
	for(unsigned i=0;i<PCI_NUM_BARS;i++){
		if((pdev->resource[i].flags&PCI_RESOURCE_MEM)&&pci_resource_len(pdev,i)>=R8169_MMIO_MIN){
			*bar=i;
			return 0;
		}
	}
	RET(ENODEV);
}

static int r8169_probe(pci_dev*pdev,const struct pci_device_id*id){
	r8169_private*p=NULL;
	net_device*netdev=NULL;
	uint8_t mac[6];
	uint32_t tx_config;
	int count,r;
	(void)id;
	if(unlikely(!pdev||!irq_is_ready()))RET(EPROBE_DEFER);
	if(!(p=zalloc(sizeof(*p))))RET(ENOMEM);
	p->pdev=pdev;
	p->irq=-1;
	spinlock_init(&p->lock);
	p->worker_wait=(wait_queue)wait_queue_initiator("r8169-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if((r=r8169_find_bar(pdev,&p->bar))!=0)goto disable;
	p->mmio=pci_iomap(pdev,p->bar);
	if(!p->mmio){
		r=ENODEV;
		goto disable;
	}
	p->mmio_size=pci_resource_len(pdev,p->bar);
	tx_config=r8169_read32(p,R8169_TX_CONFIG);
	if(tx_config==UINT32_MAX){
		r=EIO;
		goto disable;
	}
	p->dma_dev=pci_dma_device(pdev);
	for(unsigned i=0;i<6;i++)mac[i]=r8169_read8(p,R8169_MAC0+i);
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
		sizeof(r8169_private*),"eth%d",&r8169_netdev_ops
	);
	if(!netdev){
		r=ENOMEM;
		goto vectors;
	}
	*(r8169_private**)netdev_priv(netdev)=p;
	netdev->parent=p->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=R8169_MAX_MTU;
	netdev->tx_queue_len=R8169_TX_RING_SIZE-1;
	p->netdev=netdev;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0)goto netdev;
	if((r=netdev_register(netdev))!=0)goto netdev;
	pci_set_drvdata(pdev,p);
	(void)netdev_set_carrier(netdev,false);
	if((r=netdev_set_up(netdev,true))!=0)goto registered;
	log_info(
		"%s: RTL8169-family controller at BAR%u=%p irq %d, %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,p->bar,p->mmio,p->irq,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]
	);
	return 0;
registered:
	if(p->rx_desc||p->tx_desc||p->rx_buffers||p->tx_buffers){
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

static int r8169_pci_quiesce(pci_dev*pdev){
	r8169_private*p=pci_get_drvdata(pdev);
	bool dma_safe=false;
	uint16_t command;
	int r;
	if(!p)return 0;
	if(p->netdev&&p->netdev->registered&&(r=netdev_set_up(p->netdev,false))!=0)return r;
	if(p->rx_desc||p->tx_desc||p->rx_buffers||p->tx_buffers){
		r=r8169_quiesce_dma(p,&dma_safe);
		if(r||!dma_safe)return r?:EBUSY;
		r8169_free_rings(p);
		return 0;
	}
	pci_clear_master(pdev);
	CHKRET(pci_read_config_word(pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}

static void r8169_remove(pci_dev*pdev){
	r8169_private*p=pci_get_drvdata(pdev);
	if(!p)return;
	__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
	if(p->netdev&&p->netdev->registered)(void)netdev_unregister(p->netdev);
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->vectors_allocated)pci_free_irq_vectors(pdev);
	WARN_ON(p->rx_desc||p->tx_desc||p->rx_buffers||p->tx_buffers);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(p->netdev)netdev_put(p->netdev);
	free(p);
}

static pci_driver r8169_driver={
	.name="r8169",
	.id_table=r8169_pci_ids,
	.probe=r8169_probe,
	.quiesce=r8169_pci_quiesce,
	.remove=r8169_remove,
};

REGISTER_PCI_DRIVER(r8169_driver);
