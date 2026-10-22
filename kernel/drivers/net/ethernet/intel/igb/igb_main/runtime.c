#include "igb-main-private.h"
#include<kernel/task/handoff.h>

static void igb_update_link(igb_adapter*adapter){
	if(adapter->phydev){
		phy_trigger_machine(adapter->phydev);
		return;
	}
	(void)netdev_set_carrier(adapter->netdev,!!(igb_read(adapter,IGB_REG_STATUS)&IGB_STATUS_LU));
}

int igb_worker(void*arg){
	igb_adapter*adapter=arg;
	for(;;){
		unsigned generation;
		uintn_t flags=spinlock_lock_irqsave(&adapter->state_lock);
		while(
			!adapter->stopping&&(!adapter->opened||(
				!adapter->work_pending&&
				!__atomic_load_n(&adapter->pending_rx_errors,__ATOMIC_ACQUIRE)&&
				!__atomic_load_n(&adapter->pending_tx_errors,__ATOMIC_ACQUIRE)&&
				!__atomic_load_n(&adapter->pending_rx_drops,__ATOMIC_ACQUIRE)
			))
		){
			// where a kexec or firmware handoff can freeze it, holding nothing but the state lock it gives up
			int r=sched_handoff_wait(&adapter->work_wait,&adapter->state_lock,&flags,0);
			if(r){
				spinlock_unlock_irqrestore(&adapter->state_lock,flags);
				return r;
			}
		}
		if(adapter->stopping){
			spinlock_unlock_irqrestore(&adapter->state_lock,flags);
			break;
		}
		adapter->work_pending=false;
		adapter->worker_active=true;
		generation=adapter->generation;
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);

		for(unsigned q=0;q<IGB_ACTIVE_QUEUE_PAIRS;q++){
			flags=spinlock_lock_irqsave(&adapter->state_lock);
			if(adapter->opened&&adapter->generation==generation)
				igb_tx_reclaim_locked(adapter,&adapter->ring[q]);
			spinlock_unlock_irqrestore(&adapter->state_lock,flags);
			(void)igb_clean_rx(adapter,&adapter->ring[q],generation);
		}
		igb_update_link(adapter);
		igb_flush_stats(adapter);

		flags=spinlock_lock_irqsave(&adapter->state_lock);
		adapter->worker_active=false;
		wait_queue_wake_all(&adapter->work_wait);
		if(adapter->opened&&adapter->generation==generation)
			igb_irq_hw_enable(adapter);
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	}
	return 0;
}

bool igb_interrupt(unsigned irq,void*arg){
	igb_adapter*adapter=arg;
	uint32_t cause=0;
	uintn_t flags;
	bool handled=true;
	(void)irq;
	if(unlikely(!adapter||!adapter->io))return false;
	if(adapter->pdev->irq_mode!=PCI_IRQ_MSIX){
		cause=igb_read(adapter,IGB_REG_ICR);
		if(adapter->pdev->irq_mode==PCI_IRQ_LEGACY&&!(cause&IGB_ICR_INT_ASSERTED))return false;
		handled=cause!=0;
	}else (void)igb_read(adapter,IGB_REG_ICR);
	if(!handled)return false;
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	if(!adapter->opened){
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
		return adapter->pdev->irq_mode!=PCI_IRQ_LEGACY;
	}
	if(adapter->pdev->irq_mode==PCI_IRQ_MSIX)
		igb_write(adapter,IGB_REG_EIMC,adapter->irq_mask);
	else igb_write(adapter,IGB_REG_IMC,UINT32_MAX);
	adapter->work_pending=true;
	wait_queue_wake_all(&adapter->work_wait);
	spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	if(cause&(IGB_ICR_DOUTSYNC|IGB_ICR_DRSTA)){
		igb_rx_error(adapter);
		igb_tx_error(adapter);
		flags=spinlock_lock_irqsave(&adapter->state_lock);
		adapter->work_pending=true;
		wait_queue_wake_all(&adapter->work_wait);
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	}
	return true;
}

static igb_adapter*igb_from_netdev(net_device*dev){
	igb_adapter**slot=dev?netdev_priv(dev):NULL;
	return slot?*slot:NULL;
}

static void igb_wait_worker_idle(igb_adapter*adapter,uintn_t*flags){
	while(adapter->worker_active){
		int r=wait_queue_wait_guarded_irqsave(
			&adapter->work_wait,&adapter->state_lock,flags
		);
		/* Stop/reopen must serialize with the complete RX delivery window.
		 * A pending signal makes the guarded wait return immediately; yield
		 * without the state lock and keep draining instead of reusing rings. */
		if(r){
			spinlock_unlock_irqrestore(&adapter->state_lock,*flags);
			task_yield();
			*flags=spinlock_lock_irqsave(&adapter->state_lock);
		}
	}
}

static void igb_quiesce(igb_adapter*adapter){
	uintn_t flags;
	igb_core_irq_disable(adapter);
	igb_irq_hw_disable(adapter);
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	adapter->opened=false;
	adapter->generation++;
	adapter->work_pending=false;
	adapter->reset_done=false;
	spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	/* No worker can return another descriptor after the generation change. */
	igb_stop_hw(adapter);
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	igb_wait_worker_idle(adapter,&flags);
	spinlock_unlock_irqrestore(&adapter->state_lock,flags);
}

static int igb_open(net_device*dev){
	igb_adapter*adapter=igb_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!adapter))RET(ENODEV);
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	if(adapter->opened){
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
		return 0;
	}
	igb_wait_worker_idle(adapter,&flags);
	spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	if((r=igb_configure_hw(adapter))!=0)return r;
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	adapter->generation++;
	adapter->opened=true;
	adapter->work_pending=true;
	spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	irq_enable(adapter->irq);
	igb_irq_hw_enable(adapter);
	if(adapter->phydev&&(r=phy_start(adapter->phydev))!=0)goto fail;
	if(!adapter->phydev)igb_update_link(adapter);
	wait_queue_wake_all(&adapter->work_wait);
	return 0;
fail:
	igb_quiesce(adapter);
	(void)netdev_set_carrier(dev,false);
	return r;
}

static int igb_stop(net_device*dev){
	igb_adapter*adapter=igb_from_netdev(dev);
	if(unlikely(!adapter))RET(ENODEV);
	igb_quiesce(adapter);
	if(adapter->phydev)(void)phy_stop(adapter->phydev);
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int igb_start_xmit(net_device*dev,const void*packet,size_t length){
	igb_adapter*adapter=igb_from_netdev(dev);
	igb_ring*ring;
	igb_tx_desc*desc;
	igb_buffer*buffer;
	uintn_t flags;
	unsigned index;
	if(unlikely(!adapter||!packet||length<ETH_HLEN||length>(size_t)dev->mtu+ETH_HLEN||length>IGB_BUFFER_SIZE))RET(EINVAL);
	ring=&adapter->ring[0];
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	if(!adapter->opened){
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
		RET(ENETDOWN);
	}
	igb_tx_reclaim_locked(adapter,ring);
	if(ring->tx_used>=IGB_RING_SIZE-1U){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
		RET(ENOSPC);
	}
	index=ring->tx_next;
	desc=&ring->tx_desc[index];
	buffer=&ring->tx_buffer[index];
	memcpy(buffer->cpu,packet,length);
	dma_sync_single_for_device(adapter->dma_dev,buffer->dma,length,DMA_TO_DEVICE);
	memzero(desc,sizeof(*desc));
	desc->read.buffer_addr=igb_cpu_to_le64(buffer->dma);
	desc->read.cmd_type_len=igb_cpu_to_le32(
		(uint32_t)length|IGB_TXD_DTYP_DATA|IGB_TXD_DCMD_EOP|IGB_TXD_DCMD_IFCS|IGB_TXD_DCMD_RS|IGB_TXD_DCMD_DEXT
	);
	desc->read.olinfo_status=igb_cpu_to_le32((uint32_t)length<<IGB_TXD_PAYLEN_SHIFT);
	igb_desc_sync_device(adapter,ring,false);
	ring->tx_next=(index+1)%IGB_RING_SIZE;
	ring->tx_used++;
	if(ring->tx_used>=IGB_RING_SIZE-1U)(void)netdev_tx_stop(dev);
	mem_barrier();
	igb_write(adapter,IGB_REG_TDT(ring->queue),ring->tx_next);
	spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	return 0;
}

static int igb_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=ETH_MIN_MTU&&mtu<=ETH_DATA_LEN?0:EINVAL;
}

static int igb_set_mac_address(net_device*dev,const void*address,size_t length){
	igb_adapter*adapter=igb_from_netdev(dev);
	const uint8_t*mac=address;
	uintn_t flags;
	if(unlikely(!adapter||!mac||length!=ETH_ALEN||!ethernet_address_valid(mac)))RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	memcpy(adapter->mac,mac,ETH_ALEN);
	igb_write_mac(adapter,mac);
	spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	return 0;
}

static int igb_set_rx_mode(net_device*dev,uint32_t flags){
	igb_adapter*adapter=igb_from_netdev(dev);
	uintn_t irq_flags;
	if(unlikely(!adapter))RET(ENODEV);
	irq_flags=spinlock_lock_irqsave(&adapter->state_lock);
	igb_set_filter(adapter,flags);
	spinlock_unlock_irqrestore(&adapter->state_lock,irq_flags);
	return 0;
}

const net_device_ops igb_netdev_ops={
	.open=igb_open,
	.stop=igb_stop,
	.start_xmit=igb_start_xmit,
	.set_mtu=igb_set_mtu,
	.set_mac_address=igb_set_mac_address,
	.set_rx_mode=igb_set_rx_mode,
};
