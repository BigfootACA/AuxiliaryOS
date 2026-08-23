/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "tulip"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"tulip.h"

static tulip_private*tulip_from_netdev(net_device*dev){
	return dev?*(tulip_private**)netdev_priv(dev):NULL;
}

static int tulip_open(net_device*dev){
	tulip_private*p=tulip_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(__atomic_load_n(&p->removing,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENODEV);
	}
	if(p->running){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return 0;
	}
	/* Reopen must clear the previous worker's termination state before the
	 * replacement task is allowed to run. */
	p->stopping=false;
	p->pending=0;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if((r=tulip_alloc_rings(p))!=0)return r;
	pci_set_master(p->pdev);
	if(!(p->worker=task_create_kernel_ex(
		"tulip-rx",tulip_worker,p,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;
		goto fail_hw;
	}
	if((r=task_start(p->worker))!=0){
		task_free(p->worker);
		p->worker=NULL;
		goto fail_hw;
	}
	if((r=irq_register(p->irq,tulip_interrupt,p,"tulip"))!=0)goto fail_worker;
	p->irq_registered=true;
	if((r=tulip_hw_start(p))!=0)goto fail_irq;
	flags=spinlock_lock_irqsave(&p->lock);
	p->running=true;
	spinlock_unlock_irqrestore(&p->lock,flags);
	irq_enable(p->irq);
	tulip_write32(p,TULIP_CSR7,TULIP_STATUS_IRQ_MASK);
	tulip_media_update(p);
	return 0;
fail_irq:
	if(p->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(p->irq);
	(void)irq_unregister_handler(p->irq,tulip_interrupt,p);
	p->irq_registered=false;
fail_worker:
	flags=spinlock_lock_irqsave(&p->lock);
	p->running=false;
	p->stopping=true;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	(void)task_join(p->worker,NULL);
	p->worker=NULL;
fail_hw:
	tulip_hw_stop(p);
fail_rings:
	(void)tulip_quiesce_dma(p);
	tulip_free_rings(p);
	return r;
}

static int tulip_stop(net_device*dev){
	tulip_private*p=tulip_from_netdev(dev);
	bool device_lost;
	uintn_t flags;
	int r;
	if(!p)return 0;
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running&&!p->worker&&!p->irq_registered){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return 0;
	}
	p->running=false;
	p->stopping=true;
	device_lost=__atomic_load_n(&p->device_lost,__ATOMIC_ACQUIRE);
	if(!device_lost&&tulip_read32(p,TULIP_CSR5)==UINT32_MAX){
		device_lost=true;
		__atomic_store_n(&p->device_lost,true,__ATOMIC_RELEASE);
		__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
	}
	if(!device_lost)tulip_hw_stop(p);
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->irq_registered){
		if(p->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(p->irq);
		(void)irq_unregister_handler(p->irq,tulip_interrupt,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->worker){
		(void)task_join(p->worker,NULL);
		p->worker=NULL;
	}
	if(device_lost){
		tulip_free_rings(p);
		r=0;
	}else{
		r=tulip_quiesce_dma(p);
		if(!r)tulip_free_rings(p);
	}
	(void)netdev_set_carrier(dev,false);
	return r;
}

static int tulip_start_xmit(net_device*dev,const void*packet,size_t length){
	tulip_private*p=tulip_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!p||!packet||length<TULIP_ETH_HLEN||length>dev->mtu+TULIP_ETH_HLEN))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running||!p->link_up){
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENETDOWN);
	}
	r=tulip_tx_start_locked(p,packet,length);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return r;
}

static int tulip_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=TULIP_MIN_MTU&&mtu<=TULIP_MAX_MTU?0:EINVAL;
}

static int tulip_set_mac(net_device*dev,const void*address,size_t length){
	tulip_private*p=tulip_from_netdev(dev);
	uintn_t flags;
	bool running;
	if(unlikely(!p||!address||length!=6||!ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&p->lock);
	running=p->running;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(running)return tulip_program_mac(p,address);
	return 0;
}

static int tulip_set_rx_mode(net_device*dev,uint32_t mode){
	tulip_private*p=tulip_from_netdev(dev);
	uint32_t control;
	uintn_t flags;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(p->running){
		control=tulip_read32(p,TULIP_CSR6);
		control&=~(TULIP_MODE_PROMISC|TULIP_MODE_ACCEPT_MCAST);
		if(mode&NETDEV_F_PROMISC)
			control|=TULIP_MODE_PROMISC|TULIP_MODE_ACCEPT_MCAST;
		else if(mode&NETDEV_F_ALLMULTI)
			control|=TULIP_MODE_ACCEPT_MCAST;
		tulip_write32(p,TULIP_CSR6,control);
	}
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static const net_device_ops tulip_netdev_ops={
	.open=tulip_open,
	.stop=tulip_stop,
	.start_xmit=tulip_start_xmit,
	.set_mtu=tulip_set_mtu,
	.set_mac_address=tulip_set_mac,
	.set_rx_mode=tulip_set_rx_mode,
};

static const struct pci_device_id tulip_pci_ids[]={
	{.vendor=0x1011,.device=0x0009,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID,.driver_data=TULIP_CHIP_DC21140},
	{.vendor=0x1011,.device=0x0019,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID,.driver_data=TULIP_CHIP_DC21143},
	{},
};

static int tulip_find_bar(pci_dev*pdev,unsigned*bar){
	for(unsigned i=0;i<PCI_NUM_BARS;i++)if(
		(pdev->resource[i].flags&(PCI_RESOURCE_IO|PCI_RESOURCE_MEM))&&
		pci_resource_len(pdev,i)>=TULIP_IO_SIZE
	){
		*bar=i;
		return 0;
	}
	RET(ENODEV);
}

static int tulip_probe(pci_dev*pdev,const struct pci_device_id*id){
	tulip_private*p=NULL;
	net_device*dev=NULL;
	uint8_t mac[6];
	unsigned bar=0;
	int count,r;
	if(unlikely(!pdev||!id||!irq_is_ready()))RET(EPROBE_DEFER);
	if(!(p=zalloc(sizeof(*p))))RET(ENOMEM);
	p->pdev=pdev;
	p->dma_dev=pci_dma_device(pdev);
	p->chip=(tulip_chip)id->driver_data;
	spinlock_init(&p->lock);
	p->worker_wait=(wait_queue)wait_queue_initiator("tulip-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if((r=dma_set_mask_and_coherent(p->dma_dev,UINT32_MAX))!=0)goto disable;
	if((r=tulip_find_bar(pdev,&bar))!=0)goto disable;
	if(!(p->io=pci_iomap(pdev,bar))){
		r=ENODEV;
		goto disable;
	}
	if((r=tulip_read_mac(p,mac))!=0)goto disable;
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){
		r=count?:ENOSPC;
		goto disable;
	}
	p->vectors_allocated=true;
	r=pci_irq_vector(pdev,0);
	if(r<0){
		r=-r;
		goto vectors;
	}
	p->irq=(unsigned)r;
	dev=netdev_alloc(sizeof(tulip_private*),"eth%d",&tulip_netdev_ops);
	if(!dev){
		r=ENOMEM;
		goto vectors;
	}
	*(tulip_private**)netdev_priv(dev)=p;
	dev->parent=p->dma_dev;
	dev->type=ARPHRD_ETHER;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	dev->mtu=TULIP_MAX_MTU;
	dev->tx_queue_len=TULIP_TX_RING_SIZE-1U;
	p->netdev=dev;
	if((r=netdev_set_address(dev,mac,sizeof(mac)))!=0)goto netdev;
	if((r=netdev_register(dev))!=0)goto netdev;
	pci_set_drvdata(pdev,p);
	(void)netdev_set_carrier(dev,false);
	if((r=netdev_set_up(dev,true))!=0)goto registered;
	log_info(
		"%s: DEC Tulip at BAR%u=%p irq %u, %02x:%02x:%02x:%02x:%02x:%02x",
		dev->name,bar,p->io,p->irq,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]
	);
	return 0;
registered:
	pci_set_drvdata(pdev,NULL);
	(void)netdev_unregister(dev);
netdev:
	p->netdev=NULL;
	netdev_put(dev);
vectors:
	pci_free_irq_vectors(pdev);
	p->vectors_allocated=false;
disable:
	pci_disable_device(pdev);
fail:
	free(p);
	return r;
}

static int tulip_pci_quiesce(pci_dev*pdev){
	tulip_private*p=pci_get_drvdata(pdev);
	if(!p)return 0;
	if(p->netdev&&p->netdev->registered){
		int r=netdev_set_up(p->netdev,false);
		if(r)return r;
	}
	if(__atomic_load_n(&p->device_lost,__ATOMIC_ACQUIRE))return 0;
	return tulip_quiesce_dma(p);
}

static void tulip_remove(pci_dev*pdev){
	tulip_private*p=pci_get_drvdata(pdev);
	if(!p)return;
	__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
	if(p->netdev&&p->netdev->registered)(void)netdev_unregister(p->netdev);
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->vectors_allocated)pci_free_irq_vectors(pdev);
	if(!__atomic_load_n(&p->device_lost,__ATOMIC_ACQUIRE))
		(void)tulip_quiesce_dma(p);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(p->netdev)netdev_put(p->netdev);
	free(p);
}

bool tulip_interrupt(unsigned irq,void*arg){
	tulip_private*p=arg;
	uint32_t raw,status;
	uintn_t flags;
	(void)irq;
	if(unlikely(!p))return false;
	__atomic_add_fetch(&p->irq_active,1,__ATOMIC_ACQUIRE);
	if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&p->removing,__ATOMIC_ACQUIRE)){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	raw=tulip_read32(p,TULIP_CSR5);
	if(raw==UINT32_MAX){
		flags=spinlock_lock_irqsave(&p->lock);
		p->running=false;
		p->stopping=true;
		__atomic_store_n(&p->device_lost,true,__ATOMIC_RELEASE);
		__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)netdev_set_carrier(p->netdev,false);
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return true;
	}
	status=raw&TULIP_STATUS_IRQ_MASK;
	if(!status){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	tulip_write32(p,TULIP_CSR7,0);
	tulip_write32(p,TULIP_CSR5,status);
	flags=spinlock_lock_irqsave(&p->lock);
	p->pending|=status;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

int tulip_worker(void*arg){
	tulip_private*p=arg;
	uint64_t last_periodic=timer_read_milliseconds();
	for(;;){
		uint32_t pending;
		bool more=false;
		bool poll_link=false;
		bool poll_tx=false;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		while(!p->stopping&&!p->pending){
			int r=wait_queue_wait_guarded_irqsave_timeout(
				&p->worker_wait,&p->lock,&flags,TULIP_LINK_POLL_MS
			);
			if(r==ETIMEDOUT){
				poll_link=true;
				poll_tx=true;
				break;
			}
			if(r){
				spinlock_unlock_irqrestore(&p->lock,flags);
				return r;
			}
		}
		if(p->stopping){
			spinlock_unlock_irqrestore(&p->lock,flags);
			break;
		}
		pending=p->pending;
		p->pending=0;
		spinlock_unlock_irqrestore(&p->lock,flags);
		if(timer_read_milliseconds()-last_periodic>=TULIP_LINK_POLL_MS){
			poll_link=true;
			poll_tx=true;
		}
		poll_link=poll_link||(pending&TULIP_STATUS_LINK_MASK)!=0;
		if(pending&(
			TULIP_STATUS_TX|TULIP_STATUS_TX_STOP|TULIP_STATUS_TX_NOBUF|
			TULIP_STATUS_TX_JABBER|TULIP_STATUS_TX_UNDERFLOW
		)){
			flags=spinlock_lock_irqsave(&p->lock);
			tulip_tx_reclaim_locked(p);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		if(pending&(TULIP_STATUS_RX|TULIP_STATUS_RX_NOBUF|TULIP_STATUS_RX_STOP)||
			(p->chip==TULIP_CHIP_DC21140&&(pending&TULIP_STATUS_RX_ERROR)))
			more=tulip_rx_process(p);
		if(pending&TULIP_STATUS_RX_NOBUF)tulip_write32(p,TULIP_CSR2,0);
		if(pending&(TULIP_STATUS_TX_STOP|TULIP_STATUS_RX_STOP|TULIP_STATUS_TX_UNDERFLOW)){
			flags=spinlock_lock_irqsave(&p->lock);
			if(p->running)tulip_restart_rxtx_locked(p,(pending&TULIP_STATUS_TX_UNDERFLOW)!=0);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		if(poll_tx){
			flags=spinlock_lock_irqsave(&p->lock);
			tulip_tx_reclaim_locked(p);
			if(p->running&&p->tx_used)tulip_write32(p,TULIP_CSR1,0);
			spinlock_unlock_irqrestore(&p->lock,flags);
			last_periodic=timer_read_milliseconds();
		}
		if(poll_link)tulip_media_update(p);
		flags=spinlock_lock_irqsave(&p->lock);
		if(p->running){
			if(more)p->pending|=TULIP_STATUS_RX;
			if(p->pending)wait_queue_wake_all(&p->worker_wait);
			else tulip_write32(p,TULIP_CSR7,TULIP_STATUS_IRQ_MASK);
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return 0;
}

static pci_driver tulip_driver={
	.name="tulip",
	.id_table=tulip_pci_ids,
	.probe=tulip_probe,
	.quiesce=tulip_pci_quiesce,
	.remove=tulip_remove,
};

REGISTER_PCI_DRIVER(tulip_driver);
