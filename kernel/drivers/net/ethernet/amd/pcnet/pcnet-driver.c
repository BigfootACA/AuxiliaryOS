/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pcnet"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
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
#include<kernel/soc/dma.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"pcnet.h"

static pcnet_private*pcnet_from_netdev(net_device*dev){
	return dev?*(pcnet_private**)netdev_priv(dev):NULL;
}

static void pcnet_wait_worker_idle(pcnet_private*p,uintn_t*flags){
	while(p->worker_active){
		int r=wait_queue_wait_guarded_irqsave(&p->worker_wait,&p->lock,flags);
		if(r){
			spinlock_unlock_irqrestore(&p->lock,*flags);
			task_yield();
			*flags=spinlock_lock_irqsave(&p->lock);
		}
	}
}

static void pcnet_enable_device_irq(pcnet_private*p){
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_NORMAL);
}

static int pcnet_recover_tx_locked(pcnet_private*p){
	int r;
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_STOP);
	p->pending=0;
	if((r=pcnet_hw_start(p))!=0){
		p->running=false;
		p->link_up=false;
		p->link_known=true;
		return r;
	}
	pcnet_enable_device_irq(p);
	(void)netdev_tx_wake(p->netdev);
	return 0;
}

static void pcnet_update_link(pcnet_private*p){
	bool changed,link;
	uintn_t flags;
	if(unlikely(!p||!p->netdev))return;
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running||p->stopping){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return;
	}
	link=pcnet_link_up_locked(p);
	changed=!p->link_known||p->link_up!=link;
	p->link_up=link;
	p->link_known=true;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(!changed)return;
	(void)netdev_set_link_settings(p->netdev,NETDEV_SPEED_UNKNOWN,NETDEV_DUPLEX_UNKNOWN);
	(void)netdev_set_carrier(p->netdev,link);
	log_debug("%s: link %s",p->netdev->name,link?"up":"down");
}

static int pcnet_open(net_device*dev){
	pcnet_private*p=pcnet_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	if(p->running){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return 0;
	}
	p->stopping=false;
	p->pending=0;
	p->link_up=false;
	p->link_known=false;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if((r=pcnet_alloc_buffers(p))!=0)return r;
	pci_set_master(p->pdev);
	if(!(p->worker=task_create_kernel_ex(
		"pcnet-rx",pcnet_worker,p,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;
		goto fail_master;
	}
	if((r=task_start(p->worker))!=0){
		task_free(p->worker);
		p->worker=NULL;
		goto fail_master;
	}
	if((r=irq_register(p->irq,pcnet_interrupt,p,"pcnet"))!=0)goto fail_worker;
	p->irq_registered=true;
	flags=spinlock_lock_irqsave(&p->lock);
	p->running=true;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if((r=pcnet_hw_start(p))!=0)goto fail_irq;
	irq_enable(p->irq);
	pcnet_enable_device_irq(p);
	pcnet_update_link(p);
	return 0;
fail_irq:
	if(p->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(p->irq);
	flags=spinlock_lock_irqsave(&p->lock);
	p->running=false;
	p->stopping=true;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	(void)irq_unregister_handler(p->irq,pcnet_interrupt,p);
	p->irq_registered=false;
	(void)task_join(p->worker,NULL);
	p->worker=NULL;
fail_worker:
	if(p->worker){
		flags=spinlock_lock_irqsave(&p->lock);
		p->stopping=true;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)task_join(p->worker,NULL);
		p->worker=NULL;
	}
fail_master:
	(void)pcnet_quiesce_dma(p);
	pcnet_free_buffers(p);
	return r;
}

static int pcnet_stop(net_device*dev){
	pcnet_private*p=pcnet_from_netdev(dev);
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
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_STOP);
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(p->irq_registered){
		if(p->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(p->irq);
		(void)irq_unregister_handler(p->irq,pcnet_interrupt,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->worker){
		(void)task_join(p->worker,NULL);
		p->worker=NULL;
	}
	r=pcnet_quiesce_dma(p);
	if(r)return r;
	pcnet_free_buffers(p);
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int pcnet_start_xmit(net_device*dev,const void*packet,size_t length){
	pcnet_private*p=pcnet_from_netdev(dev);
	pcnet_tx_desc*d;
	uintn_t flags;
	unsigned index;
	int r;
	if(unlikely(!p||!packet||length<14U||length>dev->mtu+14U))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running||!p->link_up){
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENETDOWN);
	}
	if(pcnet_tx_reclaim_locked(p)&&(r=pcnet_recover_tx_locked(p))!=0){
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)netdev_set_carrier(dev,false);
		log_error("%s: TX FIFO-underflow recovery failed: %s",dev->name,strerror(r));
		return r;
	}
	if(p->tx_used>=PCNET_TX_RING_SIZE){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&p->lock,flags);
		RET(ENOSPC);
	}
	index=p->tx_next;
	d=&p->tx_ring[index];
	memcpy(p->tx_buffers+index*PCNET_BUFFER_SIZE,packet,length);
	d->base=pcnet_cpu_to_le32((uint32_t)(p->tx_buffers_dma+index*PCNET_BUFFER_SIZE));
	d->length=pcnet_cpu_to_le16((uint16_t)(0U-length));
	d->misc=0;
	__atomic_store_n(&d->status,pcnet_cpu_to_le16(PCNET_DESC_TX_DEFAULT),__ATOMIC_RELEASE);
	p->tx_next=(index+1)%PCNET_TX_RING_SIZE;
	p->tx_used++;
	if(p->tx_used>=PCNET_TX_RING_SIZE)(void)netdev_tx_stop(dev);
	pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_INTEN|PCNET_CSR0_TXPOLL|PCNET_CSR0_START);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

static int pcnet_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=PCNET_MIN_MTU&&mtu<=PCNET_MAX_MTU?0:EINVAL;
}

static int pcnet_set_mac(net_device*dev,const void*address,size_t length){
	pcnet_private*p=pcnet_from_netdev(dev);
	uintn_t flags;
	bool running;
	int r,recover;
	if(unlikely(!p||!address||length!=6||!ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&p->lock);
	running=p->running;
	if(running){
		pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_STOP);
		p->running=false;
		p->pending=0;
		pcnet_wait_worker_idle(p,&flags);
	}
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(!running)return 0;
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	r=pcnet_hw_start_address(p,address);
	if(!r){
		flags=spinlock_lock_irqsave(&p->lock);
		p->running=true;
		pcnet_enable_device_irq(p);
		spinlock_unlock_irqrestore(&p->lock,flags);
		pcnet_update_link(p);
		return 0;
	}
	recover=pcnet_hw_start(p);
	flags=spinlock_lock_irqsave(&p->lock);
	p->running=!recover;
	if(!recover)pcnet_enable_device_irq(p);
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(!recover)pcnet_update_link(p);
	else{
		(void)netdev_set_carrier(dev,false);
		log_error("pcnet MAC-address recovery failed: %s",strerror(recover));
	}
	return r;
}

static int pcnet_set_rx_mode(net_device*dev,uint32_t mode){
	pcnet_private*p=pcnet_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!p))RET(ENODEV);
	flags=spinlock_lock_irqsave(&p->lock);
	r=pcnet_program_rx_mode_locked(p,mode);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return r;
}

static const net_device_ops pcnet_netdev_ops={
	.open=pcnet_open,
	.stop=pcnet_stop,
	.start_xmit=pcnet_start_xmit,
	.set_mtu=pcnet_set_mtu,
	.set_mac_address=pcnet_set_mac,
	.set_rx_mode=pcnet_set_rx_mode,
};

static const struct pci_device_id pcnet_pci_ids[]={
	{.vendor=PCNET_VENDOR_AMD,.device=PCNET_DEVICE_LANCE,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=PCNET_VENDOR_AMD,.device=PCNET_DEVICE_HOME,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=PCNET_VENDOR_TRIDENT,.device=PCNET_DEVICE_LANCE,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static int pcnet_find_bar(pci_dev*pdev,unsigned*bar){
	for(unsigned i=0;i<PCI_NUM_BARS;i++)if(
		(pdev->resource[i].flags&(PCI_RESOURCE_IO|PCI_RESOURCE_MEM))&&
		pci_resource_len(pdev,i)>=PCNET_IO_SIZE
	){
		*bar=i;
		return 0;
	}
	RET(ENODEV);
}

static int pcnet_probe(pci_dev*pdev,const struct pci_device_id*id){
	pcnet_private*p=NULL;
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
	p->worker_wait=(wait_queue)wait_queue_initiator("pcnet-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if((r=dma_set_mask_and_coherent(p->dma_dev,UINT32_MAX))!=0)goto disable;
	if((r=pcnet_find_bar(pdev,&bar))!=0)goto disable;
	if(!(p->io=pci_iomap(pdev,bar))){
		r=ENODEV;
		goto disable;
	}
	(void)pcnet_io_read16(p,PCNET_RESET);
	for(unsigned i=0;i<6;i++)mac[i]=pcnet_io_read8(p,i);
	if(!ethernet_address_valid(mac)){
		r=EADDRNOTAVAIL;
		goto disable;
	}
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
	dev=netdev_alloc(sizeof(pcnet_private*),"eth%d",&pcnet_netdev_ops);
	if(!dev){
		r=ENOMEM;
		goto vectors;
	}
	*(pcnet_private**)netdev_priv(dev)=p;
	dev->parent=p->dma_dev;
	dev->type=ARPHRD_ETHER;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	dev->mtu=PCNET_MAX_MTU;
	dev->tx_queue_len=PCNET_TX_RING_SIZE;
	p->netdev=dev;
	if((r=netdev_set_address(dev,mac,sizeof(mac)))!=0)goto netdev;
	if((r=netdev_register(dev))!=0)goto netdev;
	pci_set_drvdata(pdev,p);
	if((r=netdev_set_up(dev,true))!=0)goto registered;
	log_info(
		"%s: AMD PCnet at BAR%u=%p irq %u, %02x:%02x:%02x:%02x:%02x:%02x",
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

static int pcnet_pci_quiesce(pci_dev*pdev){
	pcnet_private*p=pci_get_drvdata(pdev);
	if(!p)return 0;
	if(p->netdev&&p->netdev->registered){
		int r=netdev_set_up(p->netdev,false);
		if(r)return r;
	}
	return pcnet_quiesce_dma(p);
}

static void pcnet_remove(pci_dev*pdev){
	pcnet_private*p=pci_get_drvdata(pdev);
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

bool pcnet_interrupt(unsigned irq,void*arg){
	pcnet_private*p=arg;
	uint16_t status;
	uintn_t flags;
	(void)irq;
	if(unlikely(!p))return false;
	__atomic_add_fetch(&p->irq_active,1,__ATOMIC_ACQUIRE);
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running||p->removing){
		spinlock_unlock_irqrestore(&p->lock,flags);
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	status=pcnet_read_csr(p,PCNET_CSR0);
	if(status==UINT16_MAX){
		p->running=false;
		p->stopping=true;
		__atomic_store_n(&p->removing,true,__ATOMIC_RELEASE);
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
		(void)netdev_set_carrier(p->netdev,false);
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return true;
	}
	if(!(status&PCNET_CSR0_IRQ_MASK)){
		spinlock_unlock_irqrestore(&p->lock,flags);
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	pcnet_write_csr(p,PCNET_CSR0,status&~(PCNET_CSR0_INTEN|0x004fU));
	p->pending|=status;
	wait_queue_wake_all(&p->worker_wait);
	spinlock_unlock_irqrestore(&p->lock,flags);
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

int pcnet_worker(void*arg){
	pcnet_private*p=arg;
	uint64_t last_link_poll=timer_read_milliseconds();
	for(;;){
		uint16_t pending;
		bool more=false;
		bool poll_link=false;
		int recovery=0;
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		while(!p->stopping&&!p->pending){
			// where a kexec or firmware handoff can freeze it, holding nothing but the lock it gives up
			int r=sched_handoff_wait(&p->worker_wait,&p->lock,&flags,PCNET_LINK_POLL_MS);
			if(r==ETIMEDOUT){
				poll_link=true;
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
		p->worker_active=true;
		spinlock_unlock_irqrestore(&p->lock,flags);
		if(timer_read_milliseconds()-last_link_poll>=PCNET_LINK_POLL_MS)poll_link=true;
		if(pending&(PCNET_CSR0_BABL|PCNET_CSR0_MISS)){
			flags=spinlock_lock_irqsave(&p->netdev->lock);
			if(pending&PCNET_CSR0_BABL)p->netdev->stats.tx_errors++;
			if(pending&PCNET_CSR0_MISS)p->netdev->stats.rx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,flags);
		}
		if(pending&(PCNET_CSR0_TINT|PCNET_CSR0_TXPOLL)){
			flags=spinlock_lock_irqsave(&p->lock);
			if(pcnet_tx_reclaim_locked(p))recovery=pcnet_recover_tx_locked(p);
			spinlock_unlock_irqrestore(&p->lock,flags);
			if(recovery){
				(void)netdev_set_carrier(p->netdev,false);
				log_error("%s: TX FIFO-underflow recovery failed: %s",p->netdev->name,strerror(recovery));
			}
		}
		if(pending&(PCNET_CSR0_RINT|PCNET_CSR0_MISS))
			more=pcnet_rx_process(p);
		if(poll_link){
			pcnet_update_link(p);
			last_link_poll=timer_read_milliseconds();
		}
		flags=spinlock_lock_irqsave(&p->lock);
		if(p->running&&!p->stopping){
			uint16_t status=pcnet_read_csr(p,PCNET_CSR0);
			if(more)p->pending|=PCNET_CSR0_RINT;
			if(status&PCNET_CSR0_IRQ_MASK){
				pcnet_write_csr(p,PCNET_CSR0,status&~(PCNET_CSR0_INTEN|0x004fU));
				p->pending|=status;
			}else pcnet_write_csr(p,PCNET_CSR0,PCNET_CSR0_NORMAL);
		}
		p->worker_active=false;
		wait_queue_wake_all(&p->worker_wait);
		spinlock_unlock_irqrestore(&p->lock,flags);
	}
	return 0;
}

static pci_driver pcnet_driver={
	.name="pcnet32",
	.id_table=pcnet_pci_ids,
	.probe=pcnet_probe,
	.quiesce=pcnet_pci_quiesce,
	.remove=pcnet_remove,
};

REGISTER_PCI_DRIVER(pcnet_driver);
#ifdef MODULE
MODULE_DEVICE_TABLE(pci,pcnet_pci_ids);
#endif
