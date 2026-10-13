/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intel PRO/1000 PCI/PCI-X network driver for the 8254x family. */

#include "e1000-main-private.h"

static unsigned e1000_rx_reg(e1000_adapter*a,unsigned normal,unsigned old){
	return a->mac_type==E1000_MAC_82542?old:normal;
}

static unsigned e1000_tx_reg(e1000_adapter*a,unsigned normal,unsigned old){
	return a->mac_type==E1000_MAC_82542?old:normal;
}

int e1000_quiesce_dma(e1000_adapter*a,bool*safe){
	uint16_t command;
	int reset_result,config_result;
	if(safe)*safe=false;
	reset_result=e1000_reset(a);
	/* Reset is the device-level DMA stop.  Also remove bus-master authority
	 * and verify the PCI command word before returning ring memory. */
	pci_clear_master(a->pdev);
	config_result=pci_read_config_word(a->pdev,PCI_COMMAND,&command);
	if(config_result)return config_result;
	if(command&PCI_COMMAND_MASTER)return EBUSY;
	if(reset_result)return reset_result;
	if(safe)*safe=true;
	return 0;
}

void e1000_free_rings(e1000_adapter*a){
	size_t descriptors=E1000_RING_SIZE*sizeof(e1000_rx_desc);
	size_t buffers=E1000_RING_SIZE*E1000_BUFFER_SIZE;
	if(a->tx_buffers)dma_free_coherent(a->dma_dev,buffers,a->tx_buffers,a->tx_buffers_dma);
	if(a->rx_buffers)dma_free_coherent(a->dma_dev,buffers,a->rx_buffers,a->rx_buffers_dma);
	if(a->tx_desc)dma_free_coherent(a->dma_dev,descriptors,a->tx_desc,a->tx_desc_dma);
	if(a->rx_desc)dma_free_coherent(a->dma_dev,descriptors,a->rx_desc,a->rx_desc_dma);
	a->rx_desc=NULL;
	a->tx_desc=NULL;
	a->rx_buffers=NULL;
	a->tx_buffers=NULL;
	a->rx_desc_dma=a->tx_desc_dma=0;
	a->rx_buffers_dma=a->tx_buffers_dma=0;
}

static int e1000_alloc_rings(e1000_adapter*a){
	size_t descriptors=E1000_RING_SIZE*sizeof(e1000_rx_desc);
	size_t buffers=E1000_RING_SIZE*E1000_BUFFER_SIZE;
	a->rx_desc=dma_alloc_coherent(a->dma_dev,descriptors,&a->rx_desc_dma);
	a->tx_desc=dma_alloc_coherent(a->dma_dev,descriptors,&a->tx_desc_dma);
	a->rx_buffers=dma_alloc_coherent(a->dma_dev,buffers,&a->rx_buffers_dma);
	a->tx_buffers=dma_alloc_coherent(a->dma_dev,buffers,&a->tx_buffers_dma);
	if(!a->rx_desc||!a->tx_desc||!a->rx_buffers||!a->tx_buffers){
		e1000_free_rings(a);
		RET(ENOMEM);
	}
	if((a->rx_desc_dma&0xf)||(a->tx_desc_dma&0xf)){
		e1000_free_rings(a);
		RET(EFAULT);
	}
	return 0;
}

static void e1000_init_rings(e1000_adapter*a){
	size_t descriptor_bytes=E1000_RING_SIZE*sizeof(e1000_rx_desc);
	size_t buffer_bytes=E1000_RING_SIZE*E1000_BUFFER_SIZE;
	memzero(a->rx_desc,descriptor_bytes);
	memzero(a->tx_desc,descriptor_bytes);
	memzero(a->rx_buffers,buffer_bytes);
	memzero(a->tx_buffers,buffer_bytes);
	for(unsigned i=0;i<E1000_RING_SIZE;i++){
		a->rx_desc[i].buffer_addr=a->rx_buffers_dma+i*E1000_BUFFER_SIZE;
		a->tx_desc[i].buffer_addr=a->tx_buffers_dma+i*E1000_BUFFER_SIZE;
	}
	a->rx_next=a->tx_next=a->tx_clean=a->tx_used=0;
	memzero(a->tx_packet_end,sizeof(a->tx_packet_end));
	dma_sync_single_for_device(a->dma_dev,a->rx_buffers_dma,buffer_bytes,DMA_FROM_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->tx_buffers_dma,buffer_bytes,DMA_TO_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->rx_desc_dma,descriptor_bytes,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->tx_desc_dma,descriptor_bytes,DMA_BIDIRECTIONAL);
}

static void e1000_configure_rings(e1000_adapter*a){
	unsigned rdbal=e1000_rx_reg(a,E1000_RDBAL,E1000_82542_RDBAL);
	unsigned rdbah=e1000_rx_reg(a,E1000_RDBAH,E1000_82542_RDBAH);
	unsigned rdlen=e1000_rx_reg(a,E1000_RDLEN,E1000_82542_RDLEN);
	unsigned rdh=e1000_rx_reg(a,E1000_RDH,E1000_82542_RDH);
	unsigned rdt=e1000_rx_reg(a,E1000_RDT,E1000_82542_RDT);
	unsigned tdbal=e1000_tx_reg(a,E1000_TDBAL,E1000_82542_TDBAL);
	unsigned tdbah=e1000_tx_reg(a,E1000_TDBAH,E1000_82542_TDBAH);
	unsigned tdlen=e1000_tx_reg(a,E1000_TDLEN,E1000_82542_TDLEN);
	unsigned tdh=e1000_tx_reg(a,E1000_TDH,E1000_82542_TDH);
	unsigned tdt=e1000_tx_reg(a,E1000_TDT,E1000_82542_TDT);
	uint32_t tipg;
	e1000_write(a,E1000_RCTL,0);
	e1000_write(a,E1000_TCTL,E1000_TCTL_PSP);
	e1000_write(a,rdbal,(uint32_t)a->rx_desc_dma);
	e1000_write(a,rdbah,(uint32_t)(a->rx_desc_dma>>32));
	e1000_write(a,rdlen,E1000_RING_SIZE*sizeof(e1000_rx_desc));
	e1000_write(a,rdh,0);
	e1000_write(a,rdt,E1000_RING_SIZE-1);
	e1000_write(a,tdbal,(uint32_t)a->tx_desc_dma);
	e1000_write(a,tdbah,(uint32_t)(a->tx_desc_dma>>32));
	e1000_write(a,tdlen,E1000_RING_SIZE*sizeof(e1000_tx_desc));
	e1000_write(a,tdh,0);
	e1000_write(a,tdt,0);
	if(a->mac_type==E1000_MAC_82542)tipg=10U|(2U<<10)|(10U<<20);
	else tipg=(a->media_type==E1000_MEDIA_COPPER?8U:9U)|(8U<<10)|(6U<<20);
	e1000_write(a,E1000_TIPG,tipg);
	e1000_write(a,E1000_TIDV,0);
	e1000_write(a,e1000_rx_reg(a,E1000_RDTR,E1000_82542_RDTR),0);
	if(a->mac_type>=E1000_MAC_82540){
		e1000_write(a,E1000_TADV,0);
		e1000_write(a,E1000_RADV,0);
		e1000_write(a,E1000_ITR,0);
	}
	e1000_write(a,E1000_TCTL,E1000_TCTL_EN|E1000_TCTL_PSP|E1000_TCTL_RTLC|(16U<<E1000_TCTL_CT_SHIFT)|(64U<<E1000_TCTL_COLD_SHIFT));
	e1000_write(a,E1000_RCTL,E1000_RCTL_EN|E1000_RCTL_BAM|E1000_RCTL_MPE|E1000_RCTL_SECRC);
	e1000_flush(a);
}

void e1000_tx_reclaim_locked(e1000_adapter*a){
	bool freed=false;
	while(a->tx_used){
		unsigned index=a->tx_clean,completion=index;
		e1000_tx_desc*d;
		/* 82544 PCI-X may split one packet over two descriptors.  Only
		 * the final descriptor is required to report DD, so never wait for
		 * the first descriptor's status bit. */
		if(!a->tx_packet_end[index])
			completion=(index+1U)%E1000_RING_SIZE;
		d=&a->tx_desc[completion];
		dma_sync_single_for_cpu(a->dma_dev,a->tx_desc_dma+completion*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		if(!(d->status&E1000_TXD_STAT_DD))break;
		if(d->status&E1000_TXD_STAT_ERRORS)e1000_stat_error(a,false);
		/* Release every descriptor belonging to this packet, including
		 * the non-completion descriptor of a PCI-X split packet. */
		dma_sync_single_for_cpu(a->dma_dev,a->tx_buffers_dma+index*E1000_BUFFER_SIZE,E1000_BUFFER_SIZE,DMA_TO_DEVICE);
		a->tx_desc[index].length=0;
		a->tx_desc[index].command=0;
		a->tx_desc[index].status=0;
		a->tx_packet_end[index]=false;
		dma_sync_single_for_device(a->dma_dev,a->tx_desc_dma+index*sizeof(*a->tx_desc),sizeof(*a->tx_desc),DMA_BIDIRECTIONAL);
		a->tx_clean=(index+1U)%E1000_RING_SIZE;
		a->tx_used--;
		freed=true;
		if(completion!=index){
			a->tx_desc[completion].length=0;
			a->tx_desc[completion].command=0;
			a->tx_desc[completion].status=0;
			a->tx_packet_end[completion]=false;
			dma_sync_single_for_device(
				a->dma_dev,
				a->tx_desc_dma+completion*sizeof(*a->tx_desc),sizeof(*a->tx_desc),DMA_BIDIRECTIONAL
			);
			a->tx_clean=(completion+1U)%E1000_RING_SIZE;
			a->tx_used--;
		}
	}
	if(freed)(void)netdev_tx_wake(a->netdev);
}

void e1000_rx_process(e1000_adapter*a){
	for(unsigned budget=0;budget<E1000_RX_BUDGET;budget++){
		e1000_rx_desc*d;
		uint8_t status,errors;
		uint16_t length;
		uint8_t*packet;
		unsigned index;
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		index=a->rx_next;
		d=&a->rx_desc[index];
		dma_sync_single_for_cpu(a->dma_dev,a->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		status=d->status;
		errors=d->errors;
		length=d->length;
		if(!(status&E1000_RXD_STAT_DD)){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		packet=a->rx_buffers+index*E1000_BUFFER_SIZE;
		dma_sync_single_for_cpu(a->dma_dev,a->rx_buffers_dma+index*E1000_BUFFER_SIZE,E1000_BUFFER_SIZE,DMA_FROM_DEVICE);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		if((status&E1000_RXD_STAT_EOP)&&!(errors&E1000_RXD_ERR_FRAME)&&length>=E1000_ETH_HLEN&&length<=(size_t)a->netdev->mtu+E1000_ETH_HLEN)
			(void)ethernet_receive(a->netdev,packet,length);
		else e1000_stat_error(a,true);
		flags=spinlock_lock_irqsave(&a->ring_lock);
		if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		dma_sync_single_for_device(a->dma_dev,a->rx_buffers_dma+index*E1000_BUFFER_SIZE,E1000_BUFFER_SIZE,DMA_FROM_DEVICE);
		d->length=0;
		d->checksum=0;
		d->status=0;
		d->errors=0;
		d->special=0;
		dma_sync_single_for_device(a->dma_dev,a->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		a->rx_next=(index+1)%E1000_RING_SIZE;
		e1000_write(a,e1000_rx_reg(a,E1000_RDT,E1000_82542_RDT),index);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
}

int e1000_open(net_device*dev){
	e1000_adapter*a=dev?*(e1000_adapter**)netdev_priv(dev):NULL;
	uint16_t phy_status;
	int r;
	if(unlikely(!a))RET(ENODEV);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))return 0;
	if(a->rx_desc||a->tx_desc||a->rx_buffers||a->tx_buffers)RET(EBUSY);
	if((r=e1000_alloc_rings(a))!=0)return r;
	e1000_init_rings(a);
	pci_set_master(a->pdev);
	if((r=e1000_reset(a))!=0)goto fail_rings;
	e1000_program_mac(a,dev->dev_addr);
	e1000_setup_link(a);
	if(a->media_type==E1000_MEDIA_COPPER)
		(void)e1000_mdio_read(a,1,1,&phy_status);
	e1000_configure_rings(a);
	a->worker_stopping=a->rx_pending=a->link_pending=false;
	a->rx_worker=task_create_kernel_ex(
		"e1000-rx",e1000_rx_worker,a,TASK_PRIORITY_DEFAULT,false
	);
	if(!a->rx_worker){
		r=errno?:ENOMEM;
		goto fail_hw;
	}
	if((r=task_start(a->rx_worker))!=0){
		task_free(a->rx_worker);
		a->rx_worker=NULL;
		goto fail_hw;
	}
	if((r=irq_register(a->irq,e1000_interrupt,a,"e1000"))!=0)
		goto fail_worker;
	a->irq_registered=true;
	__atomic_store_n(&a->running,true,__ATOMIC_RELEASE);
	(void)e1000_read(a,E1000_ICR);
	irq_enable(a->irq);
	e1000_write(a,E1000_IMS,E1000_INT_MASK);
	e1000_flush(a);
	e1000_update_link(a);
	return 0;
fail_worker:
	{
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		a->worker_stopping=true;
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
	(void)task_join(a->rx_worker,NULL);
	a->rx_worker=NULL;
fail_hw:
	e1000_write(a,E1000_IMC,UINT32_MAX);
	e1000_write(a,E1000_RCTL,0);
	e1000_write(a,E1000_TCTL,0);
	e1000_flush(a);
fail_rings:
	{
		bool dma_safe=false;
		int qr=e1000_quiesce_dma(a,&dma_safe);
		if(dma_safe)e1000_free_rings(a);
		else log_error("%s: DMA could not be quiesced; retaining rings",a->netdev?a->netdev->name:a->pdev->name);
		if(!r)r=qr;
	}
	return r;
}

int e1000_stop(net_device*dev){
	e1000_adapter*a=dev?*(e1000_adapter**)netdev_priv(dev):NULL;
	uintn_t flags;
	bool dma_safe=false;
	int r;
	if(!a||!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))return 0;
	flags=spinlock_lock_irqsave(&a->ring_lock);
	e1000_write(a,E1000_IMC,UINT32_MAX);
	(void)e1000_read(a,E1000_ICR);
	__atomic_store_n(&a->running,false,__ATOMIC_RELEASE);
	e1000_write(a,E1000_RCTL,e1000_read(a,E1000_RCTL)&~E1000_RCTL_EN);
	e1000_write(a,E1000_TCTL,e1000_read(a,E1000_TCTL)&~E1000_TCTL_EN);
	a->worker_stopping=true;
	wait_queue_wake_all(&a->worker_wait);
	e1000_flush(a);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	if(a->irq_registered){
		(void)irq_unregister_handler(a->irq,e1000_interrupt,a);
		a->irq_registered=false;
	}
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(a->rx_worker){
		(void)task_join(a->rx_worker,NULL);
		a->rx_worker=NULL;
	}
	r=e1000_quiesce_dma(a,&dma_safe);
	if(dma_safe)e1000_free_rings(a);
	else log_error("%s: DMA could not be quiesced; retaining rings",a->netdev->name);
	a->link_up=false;
	(void)netdev_set_carrier(dev,false);
	return r;
}

int e1000_start_xmit(net_device*dev,const void*packet,size_t length){
	e1000_adapter*a=dev?*(e1000_adapter**)netdev_priv(dev):NULL;
	e1000_tx_desc*d,*last;
	dma_addr_t buffer_dma;
	unsigned index,last_index,needed=1;
	uint8_t final_command;
	uintn_t flags;
	if(unlikely(!a||!packet||length<E1000_ETH_HLEN||length>dev->mtu+E1000_ETH_HLEN))RET(EINVAL);
	flags=spinlock_lock_irqsave(&a->ring_lock);
	if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		RET(ENETDOWN);
	}
	e1000_tx_reclaim_locked(a);
	index=a->tx_next;
	buffer_dma=a->tx_buffers_dma+index*E1000_BUFFER_SIZE;
	if(a->mac_type==E1000_MAC_82544&&(e1000_read(a,E1000_STATUS)&E1000_STATUS_PCIX_MODE)&&length>4&&!((buffer_dma+length-1)&4))needed=2;
	if(a->tx_used+needed>=E1000_RING_SIZE){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		RET(ENOSPC);
	}
	d=&a->tx_desc[index];
	memcpy(a->tx_buffers+index*E1000_BUFFER_SIZE,packet,length);
	dma_sync_single_for_device(a->dma_dev,buffer_dma,length,DMA_TO_DEVICE);
	final_command=E1000_TXD_CMD_EOP|E1000_TXD_CMD_IFCS|
		(a->mac_type==E1000_MAC_82542?E1000_TXD_CMD_RPS:E1000_TXD_CMD_RS);
	d->buffer_addr=buffer_dma;
	d->length=(uint16_t)(needed==2?length-4:length);
	d->checksum_offset=0;
	d->command=needed==2?E1000_TXD_CMD_IFCS:final_command;
	d->status=0;
	d->checksum_start=0;
	d->special=0;
	dma_sync_single_for_device(a->dma_dev,a->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
	last_index=index;
	if(needed==2){
		last_index=(index+1)%E1000_RING_SIZE;
		last=&a->tx_desc[last_index];
		last->buffer_addr=buffer_dma+length-4;
		last->length=4;
		last->checksum_offset=0;
		last->command=final_command;
		last->status=0;
		last->checksum_start=0;
		last->special=0;
		dma_sync_single_for_device(a->dma_dev,a->tx_desc_dma+last_index*sizeof(*last),sizeof(*last),DMA_BIDIRECTIONAL);
	}
	a->tx_packet_end[index]=needed==1;
	if(needed==2)a->tx_packet_end[last_index]=true;
	a->tx_next=(last_index+1)%E1000_RING_SIZE;
	a->tx_used+=needed;
	if(a->tx_used>=E1000_RING_SIZE-1U)(void)netdev_tx_stop(dev);
	e1000_write(a,e1000_tx_reg(a,E1000_TDT,E1000_82542_TDT),a->tx_next);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	return 0;
}
