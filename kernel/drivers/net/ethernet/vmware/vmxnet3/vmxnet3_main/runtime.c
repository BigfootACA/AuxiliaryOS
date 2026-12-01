#include "vmxnet3-main-private.h"
#include<kernel/task/handoff.h>

static bool vmxnet3_process_events(vmxnet3_adapter*a){
	size_t offset=offsetof(vmxnet3_driver_shared,event_cause);
	uint32_t events;
	bool reset=false;
	dma_sync_single_for_cpu(a->dma_dev,a->shared_dma+offset,sizeof(uint32_t),DMA_BIDIRECTIONAL);
	events=vmxnet3_le32(a->shared->event_cause);
	if(!events)return false;
	vmxnet3_write1(a,VMXNET3_REG_ECR,events);
	if(events&VMXNET3_ECR_LINK)vmxnet3_update_link(a);
	if(events&(VMXNET3_ECR_RQERR|VMXNET3_ECR_TQERR)){
		reset=true;
		(void)vmxnet3_command(a,VMXNET3_CMD_GET_QUEUE_STATUS);
		dma_sync_single_for_cpu(a->dma_dev,a->queues_dma,sizeof(*a->queues),DMA_BIDIRECTIONAL);
		if(events&VMXNET3_ECR_RQERR){
			vmxnet3_stat_error(a,true);
			log_warn(
				"%s: receive queue error 0x%08x",a->netdev->name,
				vmxnet3_le32(a->queues->rx.status.error)
			);
		}
		if(events&VMXNET3_ECR_TQERR){
			vmxnet3_stat_error(a,false);
			log_warn(
				"%s: transmit queue error 0x%08x",a->netdev->name,
				vmxnet3_le32(a->queues->tx.status.error)
			);
		}
	}
	if(events&(VMXNET3_ECR_DIC|VMXNET3_ECR_DEBUG))
		log_warn("%s: device event 0x%08x",a->netdev->name,events);
	return reset;
}

static int vmxnet3_recover_queues(vmxnet3_adapter*a){
	uint32_t activation;
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&a->ring_lock);
	if(a->worker_stopping||__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE)){
		a->reset_pending=false;
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		return 0;
	}
	a->reset_pending=false;
	a->resetting=true;
	vmxnet3_mask_interrupt(a);
	vmxnet3_set_interrupt_control(a,true);
	__atomic_store_n(&a->running,false,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	(void)netdev_set_carrier(a->netdev,false);
	if((r=vmxnet3_quiesce_commands(a,true))!=0)goto failed;
	vmxnet3_free_dma(a);
	if((r=vmxnet3_alloc_dma(a))!=0)goto failed;
	vmxnet3_init_dma(a);
	vmxnet3_set_shared_address(a,a->shared_dma);
	activation=vmxnet3_command(a,VMXNET3_CMD_ACTIVATE_DEV);
	if(activation){
		r=EIO;
		goto failed_active;
	}
	vmxnet3_write_mac(a,a->netdev->dev_addr);
	vmxnet3_update_rx_filter(a,a->netdev->flags);
	(void)vmxnet3_command(a,VMXNET3_CMD_UPDATE_VLAN_FILTERS);
	mem_barrier();
	vmxnet3_write0(a,VMXNET3_REG_RXPROD,a->rx_prod[0]);
	vmxnet3_write0(a,VMXNET3_REG_RXPROD2,a->rx_prod[1]);
	flags=spinlock_lock_irqsave(&a->ring_lock);
	if(a->worker_stopping||__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		r=ENODEV;
		goto failed_active;
	}
	a->resetting=false;
	a->reset_failed=false;
	__atomic_store_n(&a->running,true,__ATOMIC_RELEASE);
	/* Keep stop() excluded until both the shared control word and the MMIO
	 * mask agree with running=true.  Otherwise stop can mask the device and
	 * the recovery worker can immediately unmask it again. */
	vmxnet3_set_interrupt_control(a,false);
	vmxnet3_unmask_interrupt(a);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	vmxnet3_update_link(a);
	log_debug("%s: recovered queue error",a->netdev->name);
	return 0;

failed_active:
	vmxnet3_mask_interrupt(a);
	{
		int qr=vmxnet3_quiesce_commands(a,true);
		if(qr){
			r=qr;
			goto failed;
		}
	}
	vmxnet3_free_dma(a);
failed:
	flags=spinlock_lock_irqsave(&a->ring_lock);
	a->resetting=false;
	a->reset_failed=true;
	a->worker_stopping=true;
	wait_queue_wake_all(&a->worker_wait);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	(void)netdev_set_carrier(a->netdev,false);
	return r;
}

static int vmxnet3_worker(void*arg){
	vmxnet3_adapter*a=arg;
	for(;;){
		bool recover=false;
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		while(
			!a->worker_stopping&&!a->work_pending&&!a->reset_pending&&
			!__atomic_load_n(&a->pending_rx_errors,__ATOMIC_ACQUIRE)&&
			!__atomic_load_n(&a->pending_tx_errors,__ATOMIC_ACQUIRE)
		){
			// where a kexec or firmware handoff can freeze it, holding nothing but the ring lock it gives up
			int r=sched_handoff_wait(&a->worker_wait,&a->ring_lock,&flags,0);
			if(r){
				spinlock_unlock_irqrestore(&a->ring_lock,flags);
				return r;
			}
		}
		if(a->worker_stopping){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		a->work_pending=false;
		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
			vmxnet3_tx_reclaim_locked(a);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);

		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
			vmxnet3_rx_process(a);
		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
			recover=vmxnet3_process_events(a);
		if(recover){
			flags=spinlock_lock_irqsave(&a->ring_lock);
			a->reset_pending=true;
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
		}
		vmxnet3_flush_stats(a);
		if(recover){
			int r=vmxnet3_recover_queues(a);
			if(r)log_error(
				"%s: queue recovery failed: %s",a->netdev->name,strerror(r)
			);
			continue;
		}

		flags=spinlock_lock_irqsave(&a->ring_lock);
		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE))
			vmxnet3_unmask_interrupt(a);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
	return 0;
}

bool vmxnet3_interrupt(unsigned irq,void*arg){
	vmxnet3_adapter*a=arg;
	bool legacy,handled=true;
	(void)irq;
	if(unlikely(!a))return false;
	__atomic_add_fetch(&a->irq_active,1,__ATOMIC_ACQUIRE);
	legacy=a->pdev->irq_mode==PCI_IRQ_LEGACY;
	if(legacy&&!vmxnet3_read1(a,VMXNET3_REG_ICR)){
		__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)||__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE))goto done;
	vmxnet3_mask_interrupt(a);
	{
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE)){
			a->work_pending=true;
			wait_queue_wake_all(&a->worker_wait);
		}
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
done:
	__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
	return handled;
}

static int vmxnet3_open(net_device*dev){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	uint32_t activation;
	int r;
	if(unlikely(!a||a->removing))RET(ENODEV);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))return 0;
	if(a->worker||a->irq_registered||a->resetting||a->reset_failed)
		RET(EBUSY);
	if((r=vmxnet3_alloc_dma(a))!=0)return r;
	pci_set_master(a->pdev);
	vmxnet3_init_dma(a);
	vmxnet3_mask_interrupt(a);
	if((r=irq_register(a->irq,vmxnet3_interrupt,a,"vmxnet3"))!=0)
		goto free_dma;
	a->irq_registered=true;
	vmxnet3_set_shared_address(a,a->shared_dma);
	activation=vmxnet3_command(a,VMXNET3_CMD_ACTIVATE_DEV);
	if(activation){
		r=EIO;
		goto deactivate;
	}
	vmxnet3_write_mac(a,dev->dev_addr);
	vmxnet3_update_rx_filter(a,dev->flags);
	(void)vmxnet3_command(a,VMXNET3_CMD_UPDATE_VLAN_FILTERS);
	a->work_pending=false;
	a->worker_stopping=false;
	a->reset_pending=a->resetting=a->reset_failed=false;
	a->worker=task_create_kernel_ex("vmxnet3-rx",vmxnet3_worker,a,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!a->worker)){
		r=errno?:ENOMEM;
		goto deactivate;
	}
	if((r=task_start(a->worker))!=0){
		task_free(a->worker);
		a->worker=NULL;
		goto deactivate;
	}
	mem_barrier();
	vmxnet3_write0(a,VMXNET3_REG_RXPROD,a->rx_prod[0]);
	vmxnet3_write0(a,VMXNET3_REG_RXPROD2,a->rx_prod[1]);
	__atomic_store_n(&a->running,true,__ATOMIC_RELEASE);
	irq_enable(a->irq);
	vmxnet3_set_interrupt_control(a,false);
	vmxnet3_unmask_interrupt(a);
	vmxnet3_update_link(a);
	return 0;
	deactivate:
	vmxnet3_mask_interrupt(a);
	if(a->worker){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		a->worker_stopping=true;
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		(void)task_join(a->worker,NULL);
		a->worker=NULL;
	}
	{
		int qr=vmxnet3_quiesce_commands(a,true);
		if(qr){
			r=qr;
			a->reset_failed=true;
			goto unregister_irq;
		}
		if((qr=vmxnet3_disable_bus_master(a))!=0){
			r=qr;
			a->reset_failed=true;
			goto unregister_irq;
		}
	}
	unregister_irq:
	(void)irq_unregister_handler(a->irq,vmxnet3_interrupt,a);
	a->irq_registered=false;
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(a->reset_failed)return r;
	free_dma:
	pci_clear_master(a->pdev);
	vmxnet3_free_dma(a);
	return r;
}

static int vmxnet3_stop(net_device*dev){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	uintn_t flags;
	bool resetting;
	int r;
	if(!a)return 0;
	flags=spinlock_lock_irqsave(&a->ring_lock);
	if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)&&!a->resetting&&!a->reset_failed){
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		return 0;
	}
	resetting=a->resetting;
	vmxnet3_mask_interrupt(a);
	if(!resetting&&a->shared)vmxnet3_set_interrupt_control(a,true);
	__atomic_store_n(&a->running,false,__ATOMIC_RELEASE);
	a->worker_stopping=true;
	a->work_pending=false;
	a->reset_pending=false;
	wait_queue_wake_all(&a->worker_wait);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	if(a->irq_registered){
		(void)irq_unregister_handler(a->irq,vmxnet3_interrupt,a);
		a->irq_registered=false;
	}
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(a->worker)(void)task_join(a->worker,NULL);
	a->worker=NULL;
	if(a->shared&&(r=vmxnet3_quiesce_commands(a,true))!=0){
		a->resetting=false;
		a->reset_failed=true;
		(void)netdev_set_carrier(dev,false);
		return r;
	}
	if((r=vmxnet3_disable_bus_master(a))!=0){
		a->resetting=false;
		a->reset_failed=true;
		(void)netdev_set_carrier(dev,false);
		return r;
	}
	vmxnet3_free_dma(a);
	a->resetting=a->reset_failed=false;
	a->link_up=false;
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int vmxnet3_start_xmit(net_device*dev,const void*packet,size_t length){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	vmxnet3_tx_desc*desc;
	uint8_t*buffer;
	dma_addr_t buffer_dma;
	unsigned index;
	uint32_t flags;
	uintn_t irq_flags;
	if(unlikely(!a||!packet||length<ETH_HLEN||length>dev->mtu+ETH_HLEN||length>VMXNET3_BUFFER_SIZE))RET(EINVAL);
	irq_flags=spinlock_lock_irqsave(&a->ring_lock);
	if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
		RET(ENETDOWN);
	}
	vmxnet3_tx_reclaim_locked(a);
	if(a->tx_used>=VMXNET3_RING_SIZE-1){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
		RET(ENOSPC);
	}
	index=a->tx_prod;
	desc=&a->tx_ring[index];
	buffer=a->tx_buffers+index*VMXNET3_BUFFER_SIZE;
	buffer_dma=a->tx_buffers_dma+index*VMXNET3_BUFFER_SIZE;
	dma_sync_single_for_cpu(a->dma_dev,buffer_dma,VMXNET3_BUFFER_SIZE,DMA_TO_DEVICE);
	memcpy(buffer,packet,length);
	dma_sync_single_for_device(a->dma_dev,buffer_dma,length,DMA_TO_DEVICE);
	dma_sync_single_for_cpu(a->dma_dev,a->tx_ring_dma+index*sizeof(*desc),sizeof(*desc),DMA_BIDIRECTIONAL);
	flags=(uint32_t)length|(!a->tx_gen?VMXNET3_TXD_GEN:0);
	desc->addr=vmxnet3_le64(buffer_dma);
	desc->flags=vmxnet3_le32(flags);
	desc->control=vmxnet3_le32(VMXNET3_TXD_EOP|VMXNET3_TXD_CQ);
	dma_sync_single_for_device(a->dma_dev,a->tx_ring_dma+index*sizeof(*desc),sizeof(*desc),DMA_BIDIRECTIONAL);
	mem_barrier();
	desc->flags=vmxnet3_le32((uint32_t)length|(a->tx_gen?VMXNET3_TXD_GEN:0));
	dma_sync_single_for_device(
		a->dma_dev,a->tx_ring_dma+index*sizeof(*desc)+offsetof(vmxnet3_tx_desc,flags),
		sizeof(desc->flags),DMA_BIDIRECTIONAL
	);
	a->tx_prod++;
	if(a->tx_prod==VMXNET3_RING_SIZE){
		a->tx_prod=0;
		a->tx_gen^=1U;
	}
	a->tx_used++;
	if(a->tx_used>=VMXNET3_RING_SIZE-1)(void)netdev_tx_stop(dev);
	mem_barrier();
	vmxnet3_write0(a,VMXNET3_REG_TXPROD,a->tx_prod);
	spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
	return 0;
}

static int vmxnet3_set_mtu(net_device*dev,uint32_t mtu){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	if(unlikely(!a))RET(ENODEV);
	if(mtu<ETH_MIN_MTU||mtu>ETH_DATA_LEN)RET(EINVAL);
	return __atomic_load_n(&a->running,__ATOMIC_ACQUIRE)?EBUSY:0;
}

static int vmxnet3_set_mac(net_device*dev,const void*address,size_t length){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	uintn_t flags;
	if(unlikely(!a||!address||length!=ETH_ALEN||!ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&a->ring_lock);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
		vmxnet3_write_mac(a,address);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	return 0;
}

static int vmxnet3_set_rx_mode(net_device*dev,uint32_t flags){
	vmxnet3_adapter*a=dev?*(vmxnet3_adapter**)netdev_priv(dev):NULL;
	uintn_t irq_flags;
	if(unlikely(!a))RET(ENODEV);
	irq_flags=spinlock_lock_irqsave(&a->ring_lock);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
		vmxnet3_update_rx_filter(a,flags);
	spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
	return 0;
}

const net_device_ops vmxnet3_netdev_ops={
	.open=vmxnet3_open,
	.stop=vmxnet3_stop,
	.start_xmit=vmxnet3_start_xmit,
	.set_mtu=vmxnet3_set_mtu,
	.set_mac_address=vmxnet3_set_mac,
	.set_rx_mode=vmxnet3_set_rx_mode,
};

const char*vmxnet3_irq_mode(const pci_dev*pdev){
	if(pdev->irq_mode==PCI_IRQ_MSIX)return "MSI-X";
	if(pdev->irq_mode==PCI_IRQ_MSI)return "MSI";
	return "INTx";
}
