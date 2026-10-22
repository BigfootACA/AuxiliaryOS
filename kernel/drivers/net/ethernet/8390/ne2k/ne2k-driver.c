/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "ne2k"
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
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<platform.h>
#include"ne2k.h"

enum ne2k_clone{
	NE2K_REALTEK,
	NE2K_WINBOND,
	NE2K_COMPEX,
	NE2K_KTI,
	NE2K_NETVIN,
	NE2K_VIA,
	NE2K_SURECOM,
	NE2K_WINBOND_F,
	NE2K_HOLTEK,
	NE2K_HOLTEK_32,
	NE2K_WINBOND_MISPROGRAMMED,
};

static ne2k_private*ne2k_from_netdev(net_device*dev){
	return dev?*(ne2k_private**)netdev_priv(dev):NULL;
}

static void ne2k_wait_worker_idle(ne2k_private*p,uintn_t*flags){
	while(p->worker_active){
		int r=wait_queue_wait_guarded_irqsave(&p->worker_wait,&p->lock,flags);
		if(r){
			spinlock_unlock_irqrestore(&p->lock,*flags);
			task_yield();
			*flags=spinlock_lock_irqsave(&p->lock);
		}
	}
}

static int ne2k_open(net_device*dev){
	ne2k_private*p=ne2k_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(p->running){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return 0;
	}
	/* A stopped instance leaves the worker's termination flag set. Clear it
	 * before creating the replacement worker so it cannot exit during reopen. */
	p->stopping=false;
	p->pending=0;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if((r=ne2k_hw_init(p))!=0)return r;
	p->worker=task_create_kernel_ex("ne2k-rx",ne2k_worker,p,TASK_PRIORITY_DEFAULT,false);
	if(!p->worker){
		r=errno?:ENOMEM;
		goto fail_hw;
	}
	if((r=task_start(p->worker))!=0){
		task_free(p->worker);
		p->worker=NULL;
		goto fail_hw;
	}
	if((r=irq_register(p->irq,ne2k_interrupt,p,"ne2k"))!=0)goto fail_worker;
	p->irq_registered=true;
	irq_enable(p->irq);
	flags=spinlock_lock_irqsave(&p->lock);
	p->running=true;
	ne2k_write8(p,NE2K_IMR,NE2K_ISR_MASK);
	spinlock_unlock_irqrestore(&p->lock,flags);
	(void)netdev_set_carrier(dev,true);
	return 0;
fail_worker:
	flags=spinlock_lock_irqsave(&p->lock);
	p->stopping=true;
	spinlock_unlock_irqrestore(&p->lock,flags);
	wait_queue_wake_all(&p->worker_wait);
	(void)task_join(p->worker,NULL);
	p->worker=NULL;
fail_hw:
	ne2k_hw_stop(p);
	return r;
}

static int ne2k_stop(net_device*dev){
	ne2k_private*p=ne2k_from_netdev(dev);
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
	ne2k_hw_stop(p);
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->irq_registered){
		if(p->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(p->irq);
		(void)irq_unregister_handler(p->irq,ne2k_interrupt,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->worker){
		(void)task_join(p->worker,NULL);
		p->worker=NULL;
	}
	r=ne2k_quiesce_dma(p);
	(void)netdev_set_carrier(dev,false);
	return r;
}

static int ne2k_start_xmit(net_device*dev,const void*packet,size_t length){
	ne2k_private*p=ne2k_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!p||!packet||length<14U||length>dev->mtu+14U))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running){
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENETDOWN);
	}
	if(p->recovering){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENOSPC);
	}
	r=ne2k_tx_start_locked(p,packet,length);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return r;
}

static int ne2k_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=68U&&mtu<=1500U?0:EINVAL;
}

static int ne2k_set_mac(net_device*dev,const void*address,size_t length){
	ne2k_private*p=ne2k_from_netdev(dev);
	uintn_t flags;
	bool running;
	int r,recover;
	if(unlikely(!p||!address||length!=6||!ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&p->lock);
	running=p->running;
	if(running){
		p->running=false;
		p->pending=0;
		wait_queue_wake_all(&p->worker_wait);
		ne2k_wait_worker_idle(p,&flags);
	}
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(!running)return 0;
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	r=ne2k_hw_init_address(p,address);
	if(!r){
		flags=spinlock_lock_irqsave(&p->lock);
		p->running=true;
		ne2k_write8(p,NE2K_IMR,NE2K_ISR_MASK);
		spinlock_unlock_irqrestore(&p->lock,flags);
		return 0;
	}
	recover=ne2k_hw_init(p);
	flags=spinlock_lock_irqsave(&p->lock);
	p->running=!recover;
	if(!recover)ne2k_write8(p,NE2K_IMR,NE2K_ISR_MASK);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(recover){
		(void)netdev_set_carrier(dev,false);
		log_error("ne2k MAC-address recovery failed: %s",strerror(recover));
	}
	return r;
}

static int ne2k_set_rx_mode(net_device*dev,uint32_t mode){
	ne2k_private*p=ne2k_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	p->rx_mode=mode;
	if(p->running&&!p->recovering)ne2k_program_rx_mode_locked(p,mode);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static const net_device_ops ne2k_netdev_ops={
	.open=ne2k_open,
	.stop=ne2k_stop,
	.start_xmit=ne2k_start_xmit,
	.set_mtu=ne2k_set_mtu,
	.set_mac_address=ne2k_set_mac,
	.set_rx_mode=ne2k_set_rx_mode,
};

#define NE2K_PCI_ID(_vendor,_device,_clone) {\
	.vendor=(_vendor),\
	.device=(_device),\
	.subvendor=PCI_ANY_ID,\
	.subdevice=PCI_ANY_ID,\
	.driver_data=(_clone),\
}

static const struct pci_device_id ne2k_pci_ids[]={
	NE2K_PCI_ID(0x10ec,0x8029,NE2K_REALTEK),
	NE2K_PCI_ID(0x1050,0x0940,NE2K_WINBOND),
	NE2K_PCI_ID(0x11f6,0x1401,NE2K_COMPEX),
	NE2K_PCI_ID(0x8e2e,0x3000,NE2K_KTI),
	NE2K_PCI_ID(0x4a14,0x5000,NE2K_NETVIN),
	NE2K_PCI_ID(0x1106,0x0926,NE2K_VIA),
	NE2K_PCI_ID(0x10bd,0x0e34,NE2K_SURECOM),
	NE2K_PCI_ID(0x1050,0x5a5a,NE2K_WINBOND_F),
	NE2K_PCI_ID(0x12c3,0x0058,NE2K_HOLTEK),
	NE2K_PCI_ID(0x12c3,0x5598,NE2K_HOLTEK_32),
	NE2K_PCI_ID(0x8c4a,0x1980,NE2K_WINBOND_MISPROGRAMMED),
	{},
};

static void ne2k_configure_clone(ne2k_private*p,enum ne2k_clone clone){
	p->rx_stop_page=NE2K_RX_STOP_PAGE;
	p->data_mode=NE2K_DATA_32;
	p->prom_doubled=clone==NE2K_REALTEK;
	if(clone==NE2K_VIA||clone==NE2K_HOLTEK)p->data_mode=NE2K_DATA_16;
	else if(clone==NE2K_HOLTEK_32){
		p->data_mode=NE2K_DATA_32_ONLY;
		p->rx_stop_page=NE2K_RX_STOP_PAGE_HT80229;
	}
}

static int ne2k_find_bar(pci_dev*pdev,unsigned*bar){
	for(unsigned i=0;i<PCI_NUM_BARS;i++)if(
		(pdev->resource[i].flags&PCI_RESOURCE_IO)&&pci_resource_len(pdev,i)>=NE2K_IO_SIZE
	){
		*bar=i;
		return 0;
	}
	RET(ENODEV);
}

static int ne2k_probe(pci_dev*pdev,const struct pci_device_id*id){
	ne2k_private*p=NULL;
	net_device*dev=NULL;
	uint8_t mac[6];
	unsigned bar=0;
	int count,r;
	if(unlikely(!pdev||!irq_is_ready()))RET(EPROBE_DEFER);
	if(unlikely(!id))RET(ENODEV);
	if(!(p=zalloc(sizeof(*p))))RET(ENOMEM);
	p->pdev=pdev;
	p->dma_dev=pci_dma_device(pdev);
	spinlock_init(&p->lock);
	p->worker_wait=(wait_queue)wait_queue_initiator("ne2k-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if((r=ne2k_find_bar(pdev,&bar))!=0)goto disable;
	if(!(p->io=pci_iomap(pdev,bar))){
		r=ENODEV;
		goto disable;
	}
	if(!(p->rx_scratch=zalloc(NE2K_MAX_FRAME))){
		r=ENOMEM;
		goto disable;
	}
	ne2k_configure_clone(p,(enum ne2k_clone)id->driver_data);
	if((r=ne2k_read_prom(p,mac))!=0)goto scratch;
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){
		r=count?:ENOSPC;
		goto scratch;
	}
	p->vectors_allocated=true;
	r=pci_irq_vector(pdev,0);
	if(r<0){
		r=-r;
		goto vectors;
	}
	p->irq=(unsigned)r;
	dev=netdev_alloc(sizeof(ne2k_private*),"eth%d",&ne2k_netdev_ops);
	if(!dev){
		r=ENOMEM;
		goto vectors;
	}
	*(ne2k_private**)netdev_priv(dev)=p;
	dev->parent=p->dma_dev;
	dev->type=ARPHRD_ETHER;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	dev->mtu=1500;
	dev->tx_queue_len=1;
	p->netdev=dev;
	p->rx_mode=dev->flags;
	if((r=netdev_set_address(dev,mac,sizeof(mac)))!=0)goto netdev;
	if((r=netdev_register(dev))!=0)goto netdev;
	pci_set_drvdata(pdev,p);
	if((r=netdev_set_up(dev,true))!=0)goto registered;
	log_info(
		"%s: NE2000 PCI at BAR%u=%p irq %u, %02x:%02x:%02x:%02x:%02x:%02x",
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
scratch:
	free(p->rx_scratch);
disable:
	pci_disable_device(pdev);
fail:
	free(p);
	return r;
}

static int ne2k_pci_quiesce(pci_dev*pdev){
	ne2k_private*p=pci_get_drvdata(pdev);
	if(!p)return 0;
	if(p->netdev&&p->netdev->registered){
		int r=netdev_set_up(p->netdev,false);
		if(r)return r;
	}
	return ne2k_quiesce_dma(p);
}

static void ne2k_remove(pci_dev*pdev){
	ne2k_private*p=pci_get_drvdata(pdev);
	if(!p)return;
	__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
	if(p->netdev&&p->netdev->registered)(void)netdev_unregister(p->netdev);
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->vectors_allocated)pci_free_irq_vectors(pdev);
	(void)ne2k_quiesce_dma(p);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(p->netdev)netdev_put(p->netdev);
	free(p->rx_scratch);
	free(p);
}

bool ne2k_interrupt(unsigned irq,void*arg){
	ne2k_private*p=arg;
	uint8_t raw,status;
	uintn_t flags;
	(void)irq;
	if(unlikely(!p))return false;
	__atomic_add_fetch(&p->irq_active,1,__ATOMIC_ACQUIRE);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!__atomic_load_n(&p->running,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&p->removing,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&p->lock,flags);
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	ne2k_select_page(p,0);
	raw=ne2k_read8(p,NE2K_ISR);
	if(raw==UINT8_MAX){
		p->running=false;
		p->stopping=true;
		p->removing=true;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)netdev_set_carrier(p->netdev,false);
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return true;
	}
	status=raw&NE2K_ISR_MASK;
	if(!status){
		spinlock_unlock_irqrestore(&p->lock,flags);
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	ne2k_write8(p,NE2K_IMR,0);
	ne2k_write8(p,NE2K_ISR,status&~NE2K_ISR_OVER);
	p->pending|=status;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

int ne2k_worker(void*arg){
	ne2k_private*p=arg;
	for(;;){
		uint16_t pending;
		bool more;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		while(!p->stopping&&!p->pending){
			// where a kexec or firmware handoff can freeze it, holding nothing but the lock it gives up
			int r=sched_handoff_wait(&p->worker_wait,&p->lock,&flags,0);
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
		p->worker_active=true;
		spinlock_unlock_irqrestore(&p->lock,flags);
		more=false;
		if(pending&NE2K_ISR_OVER)more=ne2k_rx_overrun(p,pending);
		else if(pending&(NE2K_ISR_RX|NE2K_ISR_RX_ERR))more=ne2k_rx_process(p);
		if(pending&(NE2K_ISR_TX|NE2K_ISR_TX_ERR)){
			flags=spinlock_lock_irqsave(&p->lock);
			ne2k_tx_reclaim_locked(p,pending);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		flags=spinlock_lock_irqsave(&p->lock);
		if(p->running){
			if(more)p->pending|=NE2K_ISR_RX;
			if(p->pending)wait_queue_wake_all(&p->worker_wait);
			else ne2k_write8(p,NE2K_IMR,NE2K_ISR_MASK);
		}
		p->worker_active=false;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return 0;
}

static pci_driver ne2k_driver={
	.name="ne2k-pci",
	.id_table=ne2k_pci_ids,
	.probe=ne2k_probe,
	.quiesce=ne2k_pci_quiesce,
	.remove=ne2k_remove,
};

REGISTER_PCI_DRIVER(ne2k_driver);
