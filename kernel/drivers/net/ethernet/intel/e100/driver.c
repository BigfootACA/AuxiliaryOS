/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intel PRO/100 8255x PCI network driver. */

#define TAG "e100"
#include<defines.h>
#include<assert.h>
#include<errno.h>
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
#include<kernel/soc/dma.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"e100.h"

#define E100_WATCHDOG_MS 2000U

static e100_private*e100_from_netdev(net_device*dev){
	return dev?*(e100_private**)netdev_priv(dev):NULL;
}

static void e100_enable_device_irq(e100_private*p){
	e100_write8(p,E100_SCB_CMD_HI,E100_IRQ_ENABLE);
	(void)e100_read8(p,E100_SCB_STATUS);
}

static int e100_open(net_device*dev){
	e100_private*p=e100_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(p->running){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return 0;
	}
	p->stopping=false;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if((r=e100_alloc_buffers(p))!=0)return r;
	pci_set_master(p->pdev);
	if(!(p->worker=task_create_kernel_ex(
		"e100-rx",e100_worker,p,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;
		goto fail_master;
	}
	if((r=task_start(p->worker))!=0){
		task_free(p->worker);
		p->worker=NULL;
		goto fail_master;
	}
	if((r=irq_register(p->irq,e100_interrupt,p,"e100"))!=0)goto fail_worker;
	p->irq_registered=true;
	if((r=e100_hw_start(p))!=0)goto fail_irq;
	flags=spinlock_lock_irqsave(&p->lock);
	p->running=true;
	p->pending=0;
	spinlock_unlock_irqrestore(&p->lock,flags);
	irq_enable(p->irq);
	e100_enable_device_irq(p);
	(void)netdev_set_carrier(dev,true);
	return 0;
fail_irq:
	if(p->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(p->irq);
	(void)irq_unregister_handler(p->irq,e100_interrupt,p);
	p->irq_registered=false;
fail_worker:
	flags=spinlock_lock_irqsave(&p->lock);
	p->stopping=true;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->worker){
		(void)task_join(p->worker,NULL);
		p->worker=NULL;
	}
fail_master:
	(void)e100_quiesce_dma(p);
	e100_free_buffers(p);
	return r;
}

static int e100_stop(net_device*dev){
	e100_private*p=e100_from_netdev(dev);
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
	e100_write8(p,E100_SCB_CMD_HI,E100_IRQ_DISABLE);
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->irq_registered){
		if(p->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(p->irq);
		(void)irq_unregister_handler(p->irq,e100_interrupt,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->worker){
		(void)task_join(p->worker,NULL);
		p->worker=NULL;
	}
	r=e100_quiesce_dma(p);
	if(r)return r;
	e100_free_buffers(p);
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int e100_start_xmit(net_device*dev,const void*packet,size_t length){
	e100_private*p=e100_from_netdev(dev);
	if(unlikely(!p))RET(ENODEV);
	return e100_xmit(p,packet,length);
}

static int e100_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=E100_MIN_MTU&&mtu<=E100_MAX_MTU?0:EINVAL;
}

static int e100_set_mac(net_device*dev,const void*address,size_t length){
	e100_private*p=e100_from_netdev(dev);
	uintn_t flags;
	bool running;
	int r,recover;
	if(unlikely(!p||!address||length!=6||!ethernet_address_valid(address)))
		RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&p->lock);
	running=p->running;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(!running)return 0;
	r=e100_program_mac(p,address);
	if(!r)return 0;
	recover=e100_hw_start(p);
	if(recover){
		flags=spinlock_lock_irqsave(&p->lock);
		p->running=false;
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)netdev_set_carrier(dev,false);
		log_error("e100 MAC-address recovery failed: %s",strerror(recover));
	}else{
		flags=spinlock_lock_irqsave(&p->lock);
		if(p->running&&!p->stopping)e100_enable_device_irq(p);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return r;
}

static int e100_set_rx_mode(net_device*dev,uint32_t flags){
	e100_private*p=e100_from_netdev(dev);
	uintn_t lock_flags;
	bool running;
	if(unlikely(!p))RET(ENODEV);
	lock_flags=spinlock_lock_irqsave(&p->lock);
	running=p->running;
	spinlock_unlock_irqrestore(&p->lock,lock_flags);
	return running?e100_program_rx_mode(p,flags):0;
}

static const net_device_ops e100_netdev_ops={
	.open=e100_open,
	.stop=e100_stop,
	.start_xmit=e100_start_xmit,
	.set_mtu=e100_set_mtu,
	.set_mac_address=e100_set_mac,
	.set_rx_mode=e100_set_rx_mode,
};

#define E100_PCI_ID(_device,_data) {\
	.vendor=E100_VENDOR_INTEL,\
	.device=(_device),\
	.subvendor=PCI_ANY_ID,\
	.subdevice=PCI_ANY_ID,\
	.driver_data=(_data),\
}

static const struct pci_device_id e100_pci_ids[]={
	E100_PCI_ID(0x1029,0),
	E100_PCI_ID(0x1030,0),
	E100_PCI_ID(0x1031,3),
	E100_PCI_ID(0x1032,3),
	E100_PCI_ID(0x1033,3),
	E100_PCI_ID(0x1034,3),
	E100_PCI_ID(0x1038,3),
	E100_PCI_ID(0x1039,4),
	E100_PCI_ID(0x103a,4),
	E100_PCI_ID(0x103b,4),
	E100_PCI_ID(0x103c,4),
	E100_PCI_ID(0x103d,4),
	E100_PCI_ID(0x103e,4),
	E100_PCI_ID(0x1050,5),
	E100_PCI_ID(0x1051,5),
	E100_PCI_ID(0x1052,5),
	E100_PCI_ID(0x1053,5),
	E100_PCI_ID(0x1054,5),
	E100_PCI_ID(0x1055,5),
	E100_PCI_ID(0x1056,5),
	E100_PCI_ID(0x1057,5),
	E100_PCI_ID(0x1059,0),
	E100_PCI_ID(0x1064,6),
	E100_PCI_ID(0x1065,6),
	E100_PCI_ID(0x1066,6),
	E100_PCI_ID(0x1067,6),
	E100_PCI_ID(0x1068,6),
	E100_PCI_ID(0x1069,6),
	E100_PCI_ID(0x106a,6),
	E100_PCI_ID(0x106b,6),
	E100_PCI_ID(0x1091,7),
	E100_PCI_ID(0x1092,7),
	E100_PCI_ID(0x1093,7),
	E100_PCI_ID(0x1094,7),
	E100_PCI_ID(0x1095,7),
	E100_PCI_ID(0x10fe,7),
	E100_PCI_ID(0x1209,0),
	E100_PCI_ID(0x1229,0),
	E100_PCI_ID(0x2449,2),
	E100_PCI_ID(0x2459,2),
	E100_PCI_ID(0x245d,2),
	E100_PCI_ID(0x27dc,7),
	{},
};

static int e100_find_bar(pci_dev*pdev,unsigned*bar){
	for(unsigned i=0;i<PCI_NUM_BARS;i++)if(
		(pdev->resource[i].flags&PCI_RESOURCE_MEM)&&
		pci_resource_len(pdev,i)>=E100_CSR_MIN
	){
		*bar=i;
		return 0;
	}
	RET(ENODEV);
}

static int e100_probe(pci_dev*pdev,const struct pci_device_id*id){
	e100_private*p=NULL;
	net_device*dev=NULL;
	uint8_t mac[6];
	unsigned bar=0;
	int count,r;
	(void)id;
	if(unlikely(!pdev||!irq_is_ready()))RET(EPROBE_DEFER);
	if(!(p=zalloc(sizeof(*p))))RET(ENOMEM);
	p->pdev=pdev;
	p->dma_dev=pci_dma_device(pdev);
	spinlock_init(&p->lock);
	p->worker_wait=(wait_queue)wait_queue_initiator("e100-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if((r=e100_find_bar(pdev,&bar))!=0)goto disable;
	if(!(p->mmio=pci_iomap(pdev,bar))){
		r=ENODEV;
		goto disable;
	}
	p->bar=bar;
	p->mmio_size=pci_resource_len(pdev,bar);
	if((r=dma_set_mask_and_coherent(p->dma_dev,UINT32_MAX))!=0)goto disable;
	if((r=e100_read_mac(p,mac))!=0)goto disable;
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
	p->irq=r;
	if(!(dev=netdev_alloc(sizeof(e100_private*),"eth%d",&e100_netdev_ops))){
		r=ENOMEM;
		goto vectors;
	}
	*(e100_private**)netdev_priv(dev)=p;
	dev->parent=p->dma_dev;
	dev->type=ARPHRD_ETHER;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	dev->mtu=E100_MAX_MTU;
	dev->tx_queue_len=E100_TX_RING_SIZE-1U;
	p->netdev=dev;
	if((r=netdev_set_address(dev,mac,sizeof(mac)))!=0)goto netdev;
	if((r=netdev_register(dev))!=0)goto netdev;
	pci_set_drvdata(pdev,p);
	if((r=netdev_set_up(dev,true))!=0)goto registered;
	log_info(
		"%s: Intel 8255x at BAR%u=%p irq %d, %02x:%02x:%02x:%02x:%02x:%02x",
		dev->name,bar,p->mmio,p->irq,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]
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

static int e100_pci_quiesce(pci_dev*pdev){
	e100_private*p=pci_get_drvdata(pdev);
	if(!p)return 0;
	if(p->netdev&&p->netdev->registered){
		int r=netdev_set_up(p->netdev,false);
		if(r)return r;
	}
	return e100_quiesce_dma(p);
}

static void e100_remove(pci_dev*pdev){
	e100_private*p=pci_get_drvdata(pdev);
	if(!p)return;
	__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
	if(p->netdev&&p->netdev->registered)(void)netdev_unregister(p->netdev);
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(p->netdev)netdev_put(p->netdev);
	free(p);
}

bool e100_interrupt(unsigned irq,void*arg){
	e100_private*p=arg;
	uint8_t status;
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
	status=e100_read8(p,E100_SCB_STAT_ACK);
	if(!status||status==UINT8_MAX){
		spinlock_unlock_irqrestore(&p->lock,flags);
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	e100_write8(p,E100_SCB_STAT_ACK,status);
	e100_write8(p,E100_SCB_CMD_HI,E100_IRQ_DISABLE);
	(void)e100_read8(p,E100_SCB_STATUS);
	p->pending|=status;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

int e100_worker(void*arg){
	e100_private*p=arg;
	uint64_t last_watchdog=timer_read_milliseconds();
	for(;;){
		bool lost=false;
		bool watchdog=false;
		uint16_t pending;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		while(!p->stopping&&!p->pending){
			// where a kexec or firmware handoff can freeze it, holding nothing but the lock it gives up
			int r=sched_handoff_wait(&p->worker_wait,&p->lock,&flags,E100_WATCHDOG_MS);
			if(r==ETIMEDOUT){
				watchdog=true;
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
		if(timer_read_milliseconds()-last_watchdog>=E100_WATCHDOG_MS)
			watchdog=true;
		if(watchdog||pending&E100_SCB_STAT_RX)e100_rx_process(p);
		if(watchdog||pending&E100_SCB_STAT_TX){
			flags=spinlock_lock_irqsave(&p->lock);
			e100_tx_reclaim_locked(p);
			spinlock_unlock_irqrestore(&p->lock,flags);
		}
		if(watchdog)last_watchdog=timer_read_milliseconds();
		flags=spinlock_lock_irqsave(&p->lock);
		if(p->running&&!p->stopping){
			uint8_t status=e100_read8(p,E100_SCB_STAT_ACK);
			if(status==UINT8_MAX){
				p->running=false;
				lost=true;
			}else if(status){
				e100_write8(p,E100_SCB_STAT_ACK,status);
				p->pending|=status;
			}else e100_write8(p,E100_SCB_CMD_HI,E100_IRQ_ENABLE);
		}
		spinlock_unlock_irqrestore(&p->lock,flags);
		if(lost)(void)netdev_set_carrier(p->netdev,false);
	}
	return 0;
}

static pci_driver e100_driver={
	.name="e100",
	.id_table=e100_pci_ids,
	.probe=e100_probe,
	.quiesce=e100_pci_quiesce,
	.remove=e100_remove,
};

REGISTER_PCI_DRIVER(e100_driver);
#ifdef MODULE
MODULE_DEVICE_TABLE(pci,e100_pci_ids);
#endif
