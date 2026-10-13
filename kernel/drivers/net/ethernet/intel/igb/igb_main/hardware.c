#include "igb-main-private.h"

static uint16_t igb_le16_to_cpu(uint16_t value){
	return igb_cpu_to_le16(value);
}

static uint32_t igb_le32_to_cpu(uint32_t value){
	return igb_cpu_to_le32(value);
}

uint32_t igb_read(igb_adapter*adapter,unsigned reg){
	return mmio_read32(adapter->io+reg);
}

void igb_write(igb_adapter*adapter,unsigned reg,uint32_t value){
	mmio_write32(adapter->io+reg,value);
}

static void igb_flush(igb_adapter*adapter){
	(void)igb_read(adapter,IGB_REG_STATUS);
}

device*igb_dma_device(pci_dev*pdev){
	return pci_dma_device(pdev);
}

void igb_core_irq_disable(igb_adapter*adapter){
	/* INTx may be shared; masking the device is sufficient in that mode. */
	if(adapter->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(adapter->irq);
}

void igb_irq_hw_disable(igb_adapter*adapter){
	if(!adapter||!adapter->io)return;
	igb_write(adapter,IGB_REG_IMC,UINT32_MAX);
	igb_write(adapter,IGB_REG_EIMC,UINT32_MAX);
	igb_flush(adapter);
	(void)igb_read(adapter,IGB_REG_ICR);
}

static int igb_wait_autoread(igb_adapter*adapter){
	for(unsigned i=0;i<IGB_NVM_POLL_LIMIT;i++){
		if(igb_read(adapter,IGB_REG_EECD)&IGB_EECD_AUTO_RD)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

int igb_hw_reset(igb_adapter*adapter){
	uint32_t ctrl;
	igb_irq_hw_disable(adapter);
	igb_write(adapter,IGB_REG_RCTL,0);
	igb_write(adapter,IGB_REG_TCTL,0);
	igb_flush(adapter);
	ctrl=igb_read(adapter,IGB_REG_CTRL);
	igb_write(adapter,IGB_REG_CTRL,ctrl|IGB_CTRL_RST);
	igb_flush(adapter);
	msleep(20);
	for(unsigned i=0;i<IGB_NVM_POLL_LIMIT;i++){
		if(!(igb_read(adapter,IGB_REG_CTRL)&IGB_CTRL_RST))break;
		if(i+1==IGB_NVM_POLL_LIMIT)return ETIMEDOUT;
		cpu_relax();
	}
	if(igb_wait_autoread(adapter)!=0)log_warn("igb: %s NVM auto-read did not signal completion",adapter->pdev->name);
	ctrl=igb_read(adapter,IGB_REG_CTRL_EXT)|IGB_CTRL_EXT_DRV_LOAD;
	igb_write(adapter,IGB_REG_CTRL_EXT,ctrl);
	igb_irq_hw_disable(adapter);
	return 0;
}

int igb_quiesce_dma(igb_adapter*adapter,bool*safe){
	uint16_t command;
	int reset_result,config_result;
	if(safe)*safe=false;
	reset_result=igb_hw_reset(adapter);
	pci_clear_master(adapter->pdev);
	config_result=pci_read_config_word(adapter->pdev,PCI_COMMAND,&command);
	if(config_result)return config_result;
	if(command&PCI_COMMAND_MASTER)return EBUSY;
	if(reset_result)return reset_result;
	if(safe)*safe=true;
	return 0;
}

static void igb_desc_sync_cpu(igb_adapter*adapter,igb_ring*ring,bool rx){
	dma_sync_single_for_cpu(
		adapter->dma_dev,
		rx?ring->rx_desc_dma:ring->tx_desc_dma,IGB_RING_SIZE*(rx?sizeof(igb_rx_desc):sizeof(igb_tx_desc)),DMA_BIDIRECTIONAL
	);
}

void igb_desc_sync_device(igb_adapter*adapter,igb_ring*ring,bool rx){
	dma_sync_single_for_device(
		adapter->dma_dev,
		rx?ring->rx_desc_dma:ring->tx_desc_dma,IGB_RING_SIZE*(rx?sizeof(igb_rx_desc):sizeof(igb_tx_desc)),DMA_BIDIRECTIONAL
	);
}

void igb_free_dma(igb_adapter*adapter){
	for(unsigned q=0;q<IGB_ACTIVE_QUEUE_PAIRS;q++){
		igb_ring*ring=&adapter->ring[q];
		for(unsigned i=0;i<IGB_RING_SIZE;i++){
			if(ring->tx_buffer[i].cpu)
				dma_free_coherent(adapter->dma_dev,IGB_BUFFER_SIZE,ring->tx_buffer[i].cpu,ring->tx_buffer[i].dma);
			if(ring->rx_buffer[i].cpu)
				dma_free_coherent(adapter->dma_dev,IGB_BUFFER_SIZE,ring->rx_buffer[i].cpu,ring->rx_buffer[i].dma);
			ring->tx_buffer[i]=(igb_buffer){0};
			ring->rx_buffer[i]=(igb_buffer){0};
		}
		if(ring->tx_desc)dma_free_coherent(adapter->dma_dev,IGB_RING_SIZE*sizeof(*ring->tx_desc),ring->tx_desc,ring->tx_desc_dma);
		if(ring->rx_desc)dma_free_coherent(adapter->dma_dev,IGB_RING_SIZE*sizeof(*ring->rx_desc),ring->rx_desc,ring->rx_desc_dma);
		ring->tx_desc=NULL;
		ring->rx_desc=NULL;
	}
}

int igb_alloc_dma(igb_adapter*adapter){
	for(unsigned q=0;q<IGB_ACTIVE_QUEUE_PAIRS;q++){
		igb_ring*ring=&adapter->ring[q];
		ring->queue=q;
		ring->rx_desc=dma_alloc_coherent(adapter->dma_dev,IGB_RING_SIZE*sizeof(*ring->rx_desc),&ring->rx_desc_dma);
		ring->tx_desc=dma_alloc_coherent(adapter->dma_dev,IGB_RING_SIZE*sizeof(*ring->tx_desc),&ring->tx_desc_dma);
		if(!ring->rx_desc||!ring->tx_desc)goto fail;
		for(unsigned i=0;i<IGB_RING_SIZE;i++){
			ring->rx_buffer[i].cpu=dma_alloc_coherent(adapter->dma_dev,IGB_BUFFER_SIZE,&ring->rx_buffer[i].dma);
			ring->tx_buffer[i].cpu=dma_alloc_coherent(adapter->dma_dev,IGB_BUFFER_SIZE,&ring->tx_buffer[i].dma);
			if(!ring->rx_buffer[i].cpu||!ring->tx_buffer[i].cpu)goto fail;
		}
	}
	return 0;
fail:
	igb_free_dma(adapter);
	return ENOMEM;
}

static void igb_init_ring(igb_adapter*adapter,igb_ring*ring){
	memzero(ring->rx_desc,IGB_RING_SIZE*sizeof(*ring->rx_desc));
	memzero(ring->tx_desc,IGB_RING_SIZE*sizeof(*ring->tx_desc));
	ring->rx_next=ring->tx_next=ring->tx_clean=ring->tx_used=0;
	for(unsigned i=0;i<IGB_RING_SIZE;i++){
		ring->rx_desc[i].read.packet_addr=
			igb_cpu_to_le64(ring->rx_buffer[i].dma);
		dma_sync_single_for_device(adapter->dma_dev,ring->rx_buffer[i].dma,IGB_BUFFER_SIZE,DMA_FROM_DEVICE);
	}
	igb_desc_sync_device(adapter,ring,true);
	igb_desc_sync_device(adapter,ring,false);
}

static void igb_configure_ring(igb_adapter*adapter,igb_ring*ring){
	unsigned q=ring->queue;
	dma_addr_t rx=ring->rx_desc_dma;
	dma_addr_t tx=ring->tx_desc_dma;
	igb_write(adapter,IGB_REG_RXDCTL(q),0);
	igb_write(adapter,IGB_REG_TXDCTL(q),0);
	igb_write(adapter,IGB_REG_RDBAL(q),(uint32_t)rx);
	igb_write(adapter,IGB_REG_RDBAH(q),(uint32_t)(rx>>32));
	igb_write(adapter,IGB_REG_RDLEN(q),IGB_RING_SIZE*sizeof(*ring->rx_desc));
	igb_write(adapter,IGB_REG_RDH(q),0);
	igb_write(adapter,IGB_REG_RDT(q),0);
	igb_write(adapter,IGB_REG_SRRCTL(q),IGB_SRRCTL_BSIZE_2048|IGB_SRRCTL_ADV_ONEBUF);
	igb_write(adapter,IGB_REG_TDBAL(q),(uint32_t)tx);
	igb_write(adapter,IGB_REG_TDBAH(q),(uint32_t)(tx>>32));
	igb_write(adapter,IGB_REG_TDLEN(q),IGB_RING_SIZE*sizeof(*ring->tx_desc));
	igb_write(adapter,IGB_REG_TDH(q),0);
	igb_write(adapter,IGB_REG_TDT(q),0);
	igb_write(adapter,IGB_REG_RXDCTL(q),8U|(8U<<8)|(4U<<16)|IGB_QUEUE_ENABLE);
	igb_write(adapter,IGB_REG_TXDCTL(q),8U|(1U<<8)|(16U<<16)|IGB_QUEUE_ENABLE);
	igb_flush(adapter);
	igb_write(adapter,IGB_REG_RDT(q),IGB_RING_SIZE-1);
}

void igb_set_filter(igb_adapter*adapter,uint32_t flags){
	uint32_t rctl=igb_read(adapter,IGB_REG_RCTL);
	rctl&=~(IGB_RCTL_UPE|IGB_RCTL_MPE);
	if(flags&NETDEV_F_PROMISC)rctl|=IGB_RCTL_UPE|IGB_RCTL_MPE;
	else if(flags&(NETDEV_F_ALLMULTI|NETDEV_F_MULTICAST))rctl|=IGB_RCTL_MPE;
	igb_write(adapter,IGB_REG_RCTL,rctl);
}

static void igb_configure_interrupts(igb_adapter*adapter){
	uint32_t value;
	igb_irq_hw_disable(adapter);
	if(adapter->pdev->irq_mode==PCI_IRQ_MSIX){
		if(adapter->info->mac==IGB_MAC_82575){
			value=igb_read(adapter,IGB_REG_CTRL_EXT)|IGB_CTRL_EXT_PBA_CLR|
				IGB_CTRL_EXT_EIAME|IGB_CTRL_EXT_IRCA;
			igb_write(adapter,IGB_REG_CTRL_EXT,value);
			adapter->irq_mask=IGB_EICR_RX_QUEUE0|IGB_EICR_TX_QUEUE0|
				IGB_EICR_OTHER;
			igb_write(adapter,IGB_REG_MSIXBM(0),adapter->irq_mask);
		}else{
			igb_write(adapter,IGB_REG_GPIE,IGB_GPIE_MSIX_MODE|IGB_GPIE_PBA|IGB_GPIE_EIAME|IGB_GPIE_NSICR);
			/* RX0, TX0 and miscellaneous causes all select vector zero. */
			igb_write(adapter,IGB_REG_IVAR0,IGB_IVAR_VALID|(IGB_IVAR_VALID<<8));
			igb_write(adapter,IGB_REG_IVAR_MISC,IGB_IVAR_VALID<<8);
			adapter->irq_mask=BIT(0);
		}
		igb_write(adapter,IGB_REG_EITR(0),0);
		igb_write(adapter,IGB_REG_EIAC,adapter->irq_mask);
		igb_write(adapter,IGB_REG_EIAM,adapter->irq_mask);
	}else adapter->irq_mask=IGB_IRQ_CAUSES;
	igb_flush(adapter);
}

void igb_irq_hw_enable(igb_adapter*adapter){
	if(adapter->pdev->irq_mode==PCI_IRQ_MSIX){
		igb_write(adapter,IGB_REG_EIMS,adapter->irq_mask);
		igb_write(adapter,IGB_REG_IMS,IGB_ICR_LSC|IGB_ICR_RXSEQ|IGB_ICR_DOUTSYNC|IGB_ICR_DRSTA);
	}else{
		igb_write(adapter,IGB_REG_IAM,adapter->irq_mask);
		igb_write(adapter,IGB_REG_IMS,adapter->irq_mask);
	}
	igb_flush(adapter);
}

int igb_configure_hw(igb_adapter*adapter){
	uint32_t ctrl,rctl,tctl;
	/* Probe needs one reset to make NVM/RAR readable.  Reusing that reset
	 * for the first open avoids a second long auto-read wait. */
	if(!adapter->reset_done)CHKRET(igb_hw_reset(adapter));
	adapter->reset_done=false;
	for(unsigned i=0;i<128;i++){
		igb_write(adapter,IGB_REG_MTA(i),0);
		igb_write(adapter,IGB_REG_VFTA(i),0);
	}
	igb_write_mac(adapter,adapter->mac);
	igb_write(adapter,IGB_REG_MRQC,0);
	igb_write(adapter,IGB_REG_RXCSUM,0);
	for(unsigned q=0;q<IGB_ACTIVE_QUEUE_PAIRS;q++){
		igb_init_ring(adapter,&adapter->ring[q]);
		igb_configure_ring(adapter,&adapter->ring[q]);
	}
	ctrl=igb_read(adapter,IGB_REG_CTRL)|IGB_CTRL_SLU;
	igb_write(adapter,IGB_REG_CTRL,ctrl);
	tctl=igb_read(adapter,IGB_REG_TCTL)&~(IGB_TCTL_CT|IGB_TCTL_COLD);
	tctl|=IGB_TCTL_EN|IGB_TCTL_PSP|IGB_TCTL_RTLC|(15U<<4)|(63U<<12);
	igb_write(adapter,IGB_REG_TCTL,tctl);
	rctl=igb_read(adapter,IGB_REG_RCTL);
	rctl&=~(IGB_RCTL_UPE|IGB_RCTL_MPE);
	/* The current ABI exposes only a standard-MTU queue.  Do not enable
	 * jumbo reception beyond the buffer/MTU contract. */
	rctl|=IGB_RCTL_EN|IGB_RCTL_BAM|IGB_RCTL_SECRC;
	igb_write(adapter,IGB_REG_RCTL,rctl);
	igb_set_filter(adapter,adapter->netdev->flags);
	igb_configure_interrupts(adapter);
	return 0;
}

void igb_stop_hw(igb_adapter*adapter){
	uint32_t value;
	igb_irq_hw_disable(adapter);
	value=igb_read(adapter,IGB_REG_RCTL)&~IGB_RCTL_EN;
	igb_write(adapter,IGB_REG_RCTL,value);
	value=igb_read(adapter,IGB_REG_TCTL)&~IGB_TCTL_EN;
	igb_write(adapter,IGB_REG_TCTL,value);
	for(unsigned q=0;q<IGB_ACTIVE_QUEUE_PAIRS;q++){
		igb_write(adapter,IGB_REG_RXDCTL(q),0);
		igb_write(adapter,IGB_REG_TXDCTL(q),0);
	}
	igb_flush(adapter);
}

void igb_tx_reclaim_locked(igb_adapter*adapter,igb_ring*ring){
	bool freed=false;
	igb_desc_sync_cpu(adapter,ring,false);
	while(ring->tx_used){
		igb_tx_desc*desc=&ring->tx_desc[ring->tx_clean];
		if(!(igb_le32_to_cpu(desc->writeback.status)&IGB_TXD_STAT_DD))break;
		memzero(desc,sizeof(*desc));
		ring->tx_clean=(ring->tx_clean+1)%IGB_RING_SIZE;
		ring->tx_used--;
		freed=true;
	}
	igb_desc_sync_device(adapter,ring,false);
	if(freed)(void)netdev_tx_wake(adapter->netdev);
}

void igb_rx_error(igb_adapter*adapter){
	__atomic_add_fetch(&adapter->pending_rx_errors,1,__ATOMIC_RELAXED);
	__atomic_add_fetch(&adapter->pending_rx_drops,1,__ATOMIC_RELAXED);
}

void igb_tx_error(igb_adapter*adapter){
	__atomic_add_fetch(&adapter->pending_tx_errors,1,__ATOMIC_RELAXED);
}

void igb_flush_stats(igb_adapter*adapter){
	unsigned rx=__atomic_exchange_n(&adapter->pending_rx_errors,0,__ATOMIC_ACQ_REL);
	unsigned tx=__atomic_exchange_n(&adapter->pending_tx_errors,0,__ATOMIC_ACQ_REL);
	unsigned drops=__atomic_exchange_n(&adapter->pending_rx_drops,0,__ATOMIC_ACQ_REL);
	if(!rx&&!tx&&!drops)return;
	spinlock_lock(&adapter->netdev->lock);
	adapter->netdev->stats.rx_errors+=rx;
	adapter->netdev->stats.tx_errors+=tx;
	adapter->netdev->stats.rx_dropped+=drops;
	spinlock_unlock(&adapter->netdev->lock);
}

unsigned igb_clean_rx(igb_adapter*adapter,igb_ring*ring,unsigned generation){
	unsigned cleaned=0;
	for(;cleaned<IGB_RING_SIZE;cleaned++){
		igb_buffer*buffer;
		uint32_t status;
		uint16_t length;
		unsigned index;
		bool valid;
		uintn_t flags=spinlock_lock_irqsave(&adapter->state_lock);
		if(!adapter->opened||adapter->generation!=generation){
			spinlock_unlock_irqrestore(&adapter->state_lock,flags);
			break;
		}
		igb_desc_sync_cpu(adapter,ring,true);
		index=ring->rx_next;
		status=igb_le32_to_cpu(ring->rx_desc[index].writeback.status_error);
		if(!(status&IGB_RXD_STAT_DD)){
			spinlock_unlock_irqrestore(&adapter->state_lock,flags);
			break;
		}
		length=igb_le16_to_cpu(ring->rx_desc[index].writeback.length);
		buffer=&ring->rx_buffer[index];
		valid=(status&(IGB_RXD_STAT_DD|IGB_RXD_STAT_EOP))==(IGB_RXD_STAT_DD|IGB_RXD_STAT_EOP)&&!(status&IGB_RXD_ERR_MASK);
		valid=valid&&length>=ETH_HLEN&&length<=(size_t)adapter->netdev->mtu+ETH_HLEN;
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);

		dma_sync_single_for_cpu(adapter->dma_dev,buffer->dma,IGB_BUFFER_SIZE,DMA_FROM_DEVICE);
		if(valid)(void)ethernet_receive(adapter->netdev,buffer->cpu,length);
		else igb_rx_error(adapter);
		dma_sync_single_for_device(adapter->dma_dev,buffer->dma,IGB_BUFFER_SIZE,DMA_FROM_DEVICE);

		flags=spinlock_lock_irqsave(&adapter->state_lock);
		if(!adapter->opened||adapter->generation!=generation){
			spinlock_unlock_irqrestore(&adapter->state_lock,flags);
			break;
		}
		memzero(&ring->rx_desc[index],sizeof(ring->rx_desc[index]));
		ring->rx_desc[index].read.packet_addr=igb_cpu_to_le64(buffer->dma);
		ring->rx_next=(index+1)%IGB_RING_SIZE;
		igb_desc_sync_device(adapter,ring,true);
		mem_barrier();
		igb_write(adapter,IGB_REG_RDT(ring->queue),index);
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	}
	return cleaned;
}
