#include "e1000e-netdev-private.h"
#include<kernel/task/handoff.h>

e1000e_priv*e1000e_from_netdev(net_device*dev){
	e1000e_priv**slot=dev?netdev_priv(dev):NULL;
	return slot?*slot:NULL;
}

static void e1000e_stat_error(e1000e_priv*priv,bool receive){
	if(unlikely(!priv||!priv->netdev))return;
	/* Error causes are also reported by the hard IRQ handler.  Queue the
	 * accounting and apply it from the RX task, since netdev->lock is not
	 * IRQ-safe in the core. */
	if(receive)__atomic_add_fetch(&priv->pending_rx_errors,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&priv->pending_tx_errors,1,__ATOMIC_RELAXED);
}

static void e1000e_flush_stats(e1000e_priv*priv){
	unsigned rx=__atomic_exchange_n(&priv->pending_rx_errors,0,__ATOMIC_ACQ_REL);
	unsigned tx=__atomic_exchange_n(&priv->pending_tx_errors,0,__ATOMIC_ACQ_REL);
	if(!rx&&!tx)return;
	spinlock_lock(&priv->netdev->lock);
	priv->netdev->stats.rx_errors+=rx;
	priv->netdev->stats.tx_errors+=tx;
	spinlock_unlock(&priv->netdev->lock);
}

void e1000e_set_rx_filter_locked(e1000e_priv*priv,uint32_t flags){
	uint32_t rctl=e1000e_read(priv,E1000E_RCTL);
	rctl&=~(E1000E_RCTL_UPE|E1000E_RCTL_MPE);
	if(flags&NETDEV_F_PROMISC)rctl|=E1000E_RCTL_UPE|E1000E_RCTL_MPE;
	else if(flags&(NETDEV_F_ALLMULTI|NETDEV_F_MULTICAST))rctl|=E1000E_RCTL_MPE;
	e1000e_write(priv,E1000E_RCTL,rctl);
}

static void e1000e_tx_reclaim_locked(e1000e_priv*priv){
	bool freed=false;
	while(priv->tx_used){
		unsigned index=priv->tx_tail;
		e1000e_tx_desc*desc=&priv->tx_ring[index];
		dma_sync_single_for_cpu(priv->dma_dev,priv->tx_ring_dma+index*sizeof(*desc),sizeof(*desc),DMA_BIDIRECTIONAL);
		if(!(desc->status&E1000E_TXD_STAT_DD))break;
		if(desc->status&(E1000E_TXD_STAT_EC|E1000E_TXD_STAT_LC|E1000E_TXD_STAT_TU))e1000e_stat_error(priv,false);
		desc->length=0;
		desc->command=0;
		desc->status=0;
		dma_sync_single_for_device(priv->dma_dev,priv->tx_ring_dma+index*sizeof(*desc),sizeof(*desc),DMA_BIDIRECTIONAL);
		priv->tx_tail=(index+1U)%E1000E_TX_RING_SIZE;
		priv->tx_used--;
		freed=true;
	}
	if(freed)(void)netdev_tx_wake(priv->netdev);
}

static bool e1000e_rx_ready_locked(e1000e_priv*priv){
	e1000e_rx_desc*desc=&priv->rx_ring[priv->rx_next];
	dma_sync_single_for_cpu(priv->dma_dev,priv->rx_ring_dma+priv->rx_next*sizeof(*desc),sizeof(*desc),DMA_BIDIRECTIONAL);
	return (desc->status&E1000E_RXD_STAT_DD)!=0;
}

static void e1000e_update_link_if_open(e1000e_priv*priv){
	uintn_t flags=spinlock_lock_irqsave(&priv->state_lock);
	if(priv->opened)e1000e_update_link(priv);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
}

int e1000e_rx_worker(void*arg){
	e1000e_priv*priv=arg;
	uint8_t packet[E1000E_BUFFER_SIZE];
	for(;;){
		uint8_t status;
		uint8_t errors;
		uint16_t length;
		unsigned index;
		bool valid;
		bool deliver;
		bool do_link;
		uintn_t flags=spinlock_lock_irqsave(&priv->state_lock);
		while(
			!priv->stopping&&(!priv->opened||(
				!priv->rx_pending&&!priv->link_pending&&
				!__atomic_load_n(&priv->pending_rx_errors,__ATOMIC_ACQUIRE)&&
				!__atomic_load_n(&priv->pending_tx_errors,__ATOMIC_ACQUIRE)&&
				!e1000e_rx_ready_locked(priv)
			))
		){
			// where a kexec or firmware handoff can freeze it, holding nothing but the state lock it gives up
			int r=sched_handoff_wait(&priv->rx_wait,&priv->state_lock,&flags,0);
			if(r){
				spinlock_unlock_irqrestore(&priv->state_lock,flags);
				return r;
			}
		}
		if(priv->stopping){
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
			break;
		}
		do_link=priv->link_pending;
		priv->rx_pending=false;
		priv->link_pending=false;
		if(!e1000e_rx_ready_locked(priv)){
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
			if(do_link)e1000e_update_link_if_open(priv);
			e1000e_flush_stats(priv);
			continue;
		}
		index=priv->rx_next;
		status=priv->rx_ring[index].status;
		errors=priv->rx_ring[index].errors;
		length=e1000e_le16(priv->rx_ring[index].length);
		priv->rx_active=true;
		spinlock_unlock_irqrestore(&priv->state_lock,flags);

		dma_sync_single_for_cpu(
			priv->dma_dev,
			priv->rx_buffers_dma+(dma_addr_t)index*E1000E_BUFFER_SIZE,E1000E_BUFFER_SIZE,DMA_FROM_DEVICE
		);
		valid=(status&E1000E_RXD_STAT_EOP)&&!(errors&E1000E_RXD_ERR_FRAME)&&length>=ETH_HLEN&&length<=(size_t)priv->netdev->mtu+ETH_HLEN;
		if(valid)memcpy(packet,priv->rx_buffers+index*E1000E_BUFFER_SIZE,length);

		flags=spinlock_lock_irqsave(&priv->state_lock);
		dma_sync_single_for_device(
			priv->dma_dev,
			priv->rx_buffers_dma+(dma_addr_t)index*E1000E_BUFFER_SIZE,E1000E_BUFFER_SIZE,DMA_FROM_DEVICE
		);
		priv->rx_ring[index].length=0;
		priv->rx_ring[index].checksum=0;
		priv->rx_ring[index].status=0;
		priv->rx_ring[index].errors=0;
		priv->rx_ring[index].special=0;
		dma_sync_single_for_device(
			priv->dma_dev,
			priv->rx_ring_dma+index*sizeof(*priv->rx_ring),sizeof(*priv->rx_ring),DMA_BIDIRECTIONAL
		);
		priv->rx_next=(index+1U)%E1000E_RX_RING_SIZE;
		deliver=priv->opened;
		if(deliver)e1000e_write(priv,E1000E_RDT,index);
		spinlock_unlock_irqrestore(&priv->state_lock,flags);

		if(valid&&deliver)(void)ethernet_receive(priv->netdev,packet,length);
		else if(!valid)e1000e_stat_error(priv,true);
		/* Keep rx_active set until protocol delivery has returned.  stop()
		 * waits on this flag, preventing a packet from racing teardown. */
		flags=spinlock_lock_irqsave(&priv->state_lock);
		priv->rx_active=false;
		wait_queue_wake_all(&priv->state_wait);
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		if(do_link)e1000e_update_link_if_open(priv);
		e1000e_flush_stats(priv);
	}
	return 0;
}

static bool e1000e_interrupt(unsigned irq,void*arg){
	e1000e_priv*priv=arg;
	uint32_t cause;
	uint32_t known;
	uintn_t flags;
	bool claim;
	(void)irq;
	if(unlikely(!priv))return false;
	__atomic_add_fetch(&priv->irq_active,1,__ATOMIC_ACQUIRE);
	if(__atomic_load_n(&priv->removing,__ATOMIC_ACQUIRE)||!__atomic_load_n(&priv->opened,__ATOMIC_ACQUIRE)){
		claim=priv->pdev->irq_mode==PCI_IRQ_MSIX;
		__atomic_sub_fetch(&priv->irq_active,1,__ATOMIC_RELEASE);
		return claim;
	}
	/* ICR is read-to-clear: consume it exactly once per interrupt. */
	cause=e1000e_read(priv,E1000E_ICR);
	known=cause&(E1000E_LEGACY_IRQ_MASK|E1000E_MSIX_IRQ_MASK);
	claim=known||(cause&E1000E_ICR_ASSERTED)||priv->pdev->irq_mode==PCI_IRQ_MSIX;
	if(known){
		flags=spinlock_lock_irqsave(&priv->state_lock);
		if(priv->opened){
			if(cause&(E1000E_ICR_TXDW|E1000E_ICR_TXQ0))
				e1000e_tx_reclaim_locked(priv);
			if(cause&(E1000E_ICR_RXO|E1000E_ICR_RXSEQ))
				e1000e_stat_error(priv,true);
			if(cause&(E1000E_ICR_RXT0|E1000E_ICR_RXDMT0|E1000E_ICR_RXQ0)){
				priv->rx_pending=true;
			}
			wait_queue_wake_all(&priv->rx_wait);
		}
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		if(cause&(E1000E_ICR_LSC|E1000E_ICR_OTHER)){
			flags=spinlock_lock_irqsave(&priv->state_lock);
			priv->link_pending=true;
			wait_queue_wake_all(&priv->rx_wait);
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
		}
	}
	__atomic_sub_fetch(&priv->irq_active,1,__ATOMIC_RELEASE);
	return claim;
}

int e1000e_open(net_device*dev){
	e1000e_priv*priv=e1000e_from_netdev(dev);
	uintn_t flags;
	bool link_before_reset;
	int r;
	if(unlikely(!priv))RET(ENODEV);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(priv->opened){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		return 0;
	}
	while(priv->rx_active){
		r=wait_queue_wait_guarded_irqsave(
			&priv->state_wait,&priv->state_lock,&flags
		);
		if(r){
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
			return r;
		}
	}
	spinlock_unlock_irqrestore(&priv->state_lock,flags);

	/* Reset and PHY/NVM transactions can take tens of milliseconds.  The
	 * lifecycle lock already serializes configuration callbacks, and opened is
	 * still false, so no datapath lock is needed across this hardware setup. */
	pci_set_master(priv->pdev);
	if((r=e1000e_hw_reset(priv))!=0){
		pci_clear_master(priv->pdev);
		return r;
	}
	e1000e_configure_rings(priv);
	e1000e_write_mac(priv,dev->dev_addr);
	/* Preserve a link that the hardware already reports as negotiated.  This
	 * also avoids needlessly restarting a virtual PHY with no link partner;
	 * a down link still follows the normal MDIO setup path. */
	link_before_reset=!!(e1000e_read(priv,E1000E_STATUS)&E1000E_STATUS_LU);
	if(!link_before_reset)(void)e1000e_phy_restart(priv);
	if((r=irq_register(priv->irq,e1000e_interrupt,priv,"e1000e"))!=0){
		e1000e_hw_stop(priv);
		pci_clear_master(priv->pdev);
		return r;
	}
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(priv->removing||priv->stopping){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		(void)irq_unregister_handler(priv->irq,e1000e_interrupt,priv);
		e1000e_hw_stop(priv);
		pci_clear_master(priv->pdev);
		return ENODEV;
	}
	priv->irq_claimed=true;
	priv->link_pending=false;
	__atomic_store_n(&priv->opened,true,__ATOMIC_RELEASE);
	(void)e1000e_read(priv,E1000E_ICR);
	irq_enable(priv->irq);
	e1000e_write(priv,E1000E_RCTL,e1000e_read(priv,E1000E_RCTL)|E1000E_RCTL_EN);
	e1000e_write(priv,E1000E_TCTL,e1000e_read(priv,E1000E_TCTL)|E1000E_TCTL_EN);
	e1000e_write(priv,E1000E_IMS,priv->irq_mask);
	(void)e1000e_read(priv,E1000E_STATUS);
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	e1000e_update_link(priv);
	return 0;
}

int e1000e_stop(net_device*dev){
	e1000e_priv*priv=e1000e_from_netdev(dev);
	uintn_t flags;
	if(!priv)return 0;
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(!priv->opened){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		return 0;
	}
	e1000e_hw_stop(priv);
	__atomic_store_n(&priv->opened,false,__ATOMIC_RELEASE);
	priv->rx_pending=false;
	priv->link_pending=false;
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	if(priv->irq_claimed){
		(void)irq_unregister_handler(priv->irq,e1000e_interrupt,priv);
		priv->irq_claimed=false;
	}
	while(__atomic_load_n(&priv->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	flags=spinlock_lock_irqsave(&priv->state_lock);
	while(priv->rx_active){
		int r=wait_queue_wait_guarded_irqsave(
			&priv->state_wait,&priv->state_lock,&flags
		);
		/* Once hardware and IRQ delivery are stopped, teardown must not
		 * return while protocol delivery still owns this device.  A pending
		 * signal makes the interruptible wait return immediately, so yield
		 * outside the guard and continue the irreversible drain. */
		if(r){
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&priv->state_lock);
		}
	}
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	(void)netdev_set_carrier(dev,false);
	return 0;
}

int e1000e_start_xmit(net_device*dev,const void*packet,size_t length){
	e1000e_priv*priv=e1000e_from_netdev(dev);
	e1000e_tx_desc*desc;
	unsigned index;
	uintn_t flags;
	if(unlikely(!priv||!packet||length<ETH_HLEN||length>(size_t)dev->mtu+ETH_HLEN||length>E1000E_BUFFER_SIZE))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(!priv->opened){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		RET(ENETDOWN);
	}
	e1000e_tx_reclaim_locked(priv);
	if(priv->tx_used>=E1000E_TX_RING_SIZE-1U){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		RET(ENOSPC);
	}
	index=priv->tx_head;
	desc=&priv->tx_ring[index];
	memcpy(priv->tx_buffers+index*E1000E_BUFFER_SIZE,packet,length);
	dma_sync_single_for_device(priv->dma_dev,priv->tx_buffers_dma+(dma_addr_t)index*E1000E_BUFFER_SIZE,length,DMA_TO_DEVICE);
	desc->length=e1000e_le16((uint16_t)length);
	desc->checksum_offset=0;
	desc->command=E1000E_TXD_CMD_EOP|E1000E_TXD_CMD_IFCS|E1000E_TXD_CMD_RS;
	desc->status=0;
	desc->checksum_start=0;
	desc->special=0;
	dma_sync_single_for_device(priv->dma_dev,priv->tx_ring_dma+index*sizeof(*desc),sizeof(*desc),DMA_BIDIRECTIONAL);
	priv->tx_head=(index+1U)%E1000E_TX_RING_SIZE;
	priv->tx_used++;
	if(priv->tx_used>=E1000E_TX_RING_SIZE-1U)(void)netdev_tx_stop(dev);
	mem_barrier();
	e1000e_write(priv,E1000E_TDT,priv->tx_head);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	return 0;
}
