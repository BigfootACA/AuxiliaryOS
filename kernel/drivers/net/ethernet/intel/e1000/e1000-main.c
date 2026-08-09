/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Intel PRO/1000 PCI/PCI-X network driver for the 8254x family. */

#define TAG "e1000"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<kernel/kernel.h>
#include<kernel/log.h>
#include<kernel/irq.h>
#include<kernel/pci.h>
#include<kernel/dma.h>
#include<kernel/netdevice.h>
#include<kernel/ethernet.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<platform.h>
#include"e1000.h"

static unsigned e1000_rx_reg(e1000_adapter*a,unsigned normal,unsigned old){
	return a->mac_type==E1000_MAC_82542?old:normal;
}

static unsigned e1000_tx_reg(e1000_adapter*a,unsigned normal,unsigned old){
	return a->mac_type==E1000_MAC_82542?old:normal;
}

static void e1000_stat_error(e1000_adapter*a,bool receive){
	spinlock_lock(&a->netdev->lock);
	if(receive)a->netdev->stats.rx_errors++;
	else a->netdev->stats.tx_errors++;
	spinlock_unlock(&a->netdev->lock);
}

static void e1000_free_rings(e1000_adapter*a){
	size_t descriptors=E1000_RING_SIZE*sizeof(e1000_rx_desc);
	size_t buffers=E1000_RING_SIZE*E1000_BUFFER_SIZE;
	if(a->tx_buffers)dma_free_coherent(a->dma_dev,buffers,
		a->tx_buffers,a->tx_buffers_dma);
	if(a->rx_buffers)dma_free_coherent(a->dma_dev,buffers,
		a->rx_buffers,a->rx_buffers_dma);
	if(a->tx_desc)dma_free_coherent(a->dma_dev,descriptors,
		a->tx_desc,a->tx_desc_dma);
	if(a->rx_desc)dma_free_coherent(a->dma_dev,descriptors,
		a->rx_desc,a->rx_desc_dma);
	a->rx_desc=NULL,a->tx_desc=NULL;
	a->rx_buffers=NULL,a->tx_buffers=NULL;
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
	dma_sync_single_for_device(a->dma_dev,a->rx_buffers_dma,buffer_bytes,
		DMA_FROM_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->tx_buffers_dma,buffer_bytes,
		DMA_TO_DEVICE);
	dma_sync_single_for_device(a->dma_dev,a->rx_desc_dma,descriptor_bytes,
		DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(a->dma_dev,a->tx_desc_dma,descriptor_bytes,
		DMA_BIDIRECTIONAL);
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
	e1000_write(a,E1000_TCTL,E1000_TCTL_EN|E1000_TCTL_PSP|
		E1000_TCTL_RTLC|(16U<<E1000_TCTL_CT_SHIFT)|
		(64U<<E1000_TCTL_COLD_SHIFT));
	e1000_write(a,E1000_RCTL,E1000_RCTL_EN|E1000_RCTL_BAM|
		E1000_RCTL_MPE|E1000_RCTL_SECRC);
	e1000_flush(a);
}

static void e1000_tx_reclaim_locked(e1000_adapter*a){
	while(a->tx_used){
		unsigned index=a->tx_clean;
		e1000_tx_desc*d=&a->tx_desc[index];
		dma_sync_single_for_cpu(a->dma_dev,
			a->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		if(!(d->status&E1000_TXD_STAT_DD))break;
		if(d->status&E1000_TXD_STAT_ERRORS)e1000_stat_error(a,false);
		dma_sync_single_for_cpu(a->dma_dev,
			a->tx_buffers_dma+index*E1000_BUFFER_SIZE,E1000_BUFFER_SIZE,
			DMA_TO_DEVICE);
		d->length=0,d->command=0,d->status=0;
		dma_sync_single_for_device(a->dma_dev,
			a->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		a->tx_clean=(index+1)%E1000_RING_SIZE;
		a->tx_used--;
	}
}

static void e1000_rx_process(e1000_adapter*a){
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
		index=a->rx_next,d=&a->rx_desc[index];
		dma_sync_single_for_cpu(a->dma_dev,
			a->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		status=d->status,errors=d->errors,length=d->length;
		if(!(status&E1000_RXD_STAT_DD)){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		packet=a->rx_buffers+index*E1000_BUFFER_SIZE;
		dma_sync_single_for_cpu(a->dma_dev,
			a->rx_buffers_dma+index*E1000_BUFFER_SIZE,E1000_BUFFER_SIZE,
			DMA_FROM_DEVICE);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		if((status&E1000_RXD_STAT_EOP)&&!(errors&E1000_RXD_ERR_FRAME)&&
		   length>=E1000_ETH_HLEN&&length<=a->netdev->mtu+18U)
			(void)ethernet_receive(a->netdev,packet,length);
		else e1000_stat_error(a,true);
		flags=spinlock_lock_irqsave(&a->ring_lock);
		if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		dma_sync_single_for_device(a->dma_dev,
			a->rx_buffers_dma+index*E1000_BUFFER_SIZE,E1000_BUFFER_SIZE,
			DMA_FROM_DEVICE);
		d->length=0,d->checksum=0,d->status=0,d->errors=0,d->special=0;
		dma_sync_single_for_device(a->dma_dev,
			a->rx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
		a->rx_next=(index+1)%E1000_RING_SIZE;
		e1000_write(a,e1000_rx_reg(a,E1000_RDT,E1000_82542_RDT),index);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
}

static void e1000_update_link(e1000_adapter*a){
	uint32_t status=e1000_read(a,E1000_STATUS);
	bool link=!!(status&E1000_STATUS_LU);
	if(link!=a->link_up){
		unsigned speed=(status&E1000_STATUS_SPEED_MASK)==E1000_STATUS_SPEED_1000?
			1000:(status&E1000_STATUS_SPEED_MASK)==E1000_STATUS_SPEED_100?100:10;
		a->link_up=link;
		if(link)log_info("%s: link up, %u Mbps, %s duplex",a->netdev->name,
			speed,status&E1000_STATUS_FD?"full":"half");
		else log_info("%s: link down",a->netdev->name);
	}
	(void)netdev_set_carrier(a->netdev,link);
}

static int e1000_rx_worker(void*arg){
	e1000_adapter*a=arg;
	for(;;){
		bool receive,link;
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		while(!a->worker_stopping&&!a->rx_pending&&!a->link_pending){
			int r=wait_queue_wait_guarded_irqsave(
				&a->worker_wait,&a->ring_lock,&flags
			);
			if(r){
				spinlock_unlock_irqrestore(&a->ring_lock,flags);
				return r;
			}
		}
		if(a->worker_stopping){
			spinlock_unlock_irqrestore(&a->ring_lock,flags);
			break;
		}
		receive=a->rx_pending,link=a->link_pending;
		a->rx_pending=a->link_pending=false;
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		if(receive)e1000_rx_process(a);
		if(link)e1000_update_link(a);
	}
	return 0;
}

static bool e1000_interrupt(unsigned irq,void*arg){
	e1000_adapter*a=arg;
	uint32_t cause;
	bool running;
	(void)irq;
	if(unlikely(!a))return false;
	__atomic_add_fetch(&a->irq_active,1,__ATOMIC_ACQUIRE);
	running=__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&a->removing,__ATOMIC_ACQUIRE);
	if(!running){
		__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	cause=e1000_read(a,E1000_ICR)&E1000_INT_MASK;
	if(!cause){
		__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	if(cause&E1000_ICR_TXDW){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		e1000_tx_reclaim_locked(a);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
	if(cause&(E1000_ICR_RXT0|E1000_ICR_RXDMT0|E1000_ICR_LSC)){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		if(cause&(E1000_ICR_RXT0|E1000_ICR_RXDMT0))a->rx_pending=true;
		if(cause&E1000_ICR_LSC)a->link_pending=true;
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
	}
	if(cause&E1000_ICR_RXO)e1000_stat_error(a,true);
	__atomic_sub_fetch(&a->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

static int e1000_open(net_device*dev){
	e1000_adapter*a=dev?*(e1000_adapter**)netdev_priv(dev):NULL;
	uint16_t phy_status;
	int r;
	if(unlikely(!a))RET(ENODEV);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))return 0;
	if((r=e1000_alloc_rings(a))!=0)return r;
	e1000_init_rings(a);
	if((r=e1000_reset(a))!=0)goto fail_rings;
	e1000_program_mac(a,dev->dev_addr);
	e1000_setup_link(a);
	if(a->media_type==E1000_MEDIA_COPPER)
		(void)e1000_mdio_read(a,1,1,&phy_status);
	e1000_configure_rings(a);
	a->worker_stopping=a->rx_pending=a->link_pending=false;
	if(!(a->rx_worker=task_create_kernel_ex(
		"e1000-rx",e1000_rx_worker,a,TASK_PRIORITY_DEFAULT,false
	))){
		r=errno?:ENOMEM;
		goto fail_hw;
	}
	if((r=task_start(a->rx_worker))!=0){
		task_free(a->rx_worker),a->rx_worker=NULL;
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
	e1000_free_rings(a);
	return r;
}

static int e1000_stop(net_device*dev){
	e1000_adapter*a=dev?*(e1000_adapter**)netdev_priv(dev):NULL;
	uintn_t flags;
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
	e1000_free_rings(a);
	a->link_up=false;
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int e1000_start_xmit(net_device*dev,const void*packet,size_t length){
	e1000_adapter*a=dev?*(e1000_adapter**)netdev_priv(dev):NULL;
	e1000_tx_desc*d,*last;
	dma_addr_t buffer_dma;
	unsigned index,last_index,needed=1;
	uint8_t final_command;
	uintn_t flags;
	if(unlikely(!a||!packet||length<E1000_ETH_HLEN||
	   length>dev->mtu+E1000_ETH_HLEN))RET(EINVAL);
	flags=spinlock_lock_irqsave(&a->ring_lock);
	if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		RET(ENETDOWN);
	}
	e1000_tx_reclaim_locked(a);
	index=a->tx_next;
	buffer_dma=a->tx_buffers_dma+index*E1000_BUFFER_SIZE;
	if(a->mac_type==E1000_MAC_82544&&
	   (e1000_read(a,E1000_STATUS)&E1000_STATUS_PCIX_MODE)&&length>4&&
	   !((buffer_dma+length-1)&4))needed=2;
	if(a->tx_used+needed>=E1000_RING_SIZE){
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		RET(ENOSPC);
	}
	d=&a->tx_desc[index];
	memcpy(a->tx_buffers+index*E1000_BUFFER_SIZE,packet,length);
	dma_sync_single_for_device(a->dma_dev,
		buffer_dma,length,DMA_TO_DEVICE);
	final_command=E1000_TXD_CMD_EOP|E1000_TXD_CMD_IFCS|
		(a->mac_type==E1000_MAC_82542?E1000_TXD_CMD_RPS:E1000_TXD_CMD_RS);
	d->buffer_addr=buffer_dma;
	d->length=(uint16_t)(needed==2?length-4:length);
	d->checksum_offset=0;
	d->command=needed==2?E1000_TXD_CMD_IFCS:final_command;
	d->status=0,d->checksum_start=0,d->special=0;
	dma_sync_single_for_device(a->dma_dev,
		a->tx_desc_dma+index*sizeof(*d),sizeof(*d),DMA_BIDIRECTIONAL);
	last_index=index;
	if(needed==2){
		last_index=(index+1)%E1000_RING_SIZE,last=&a->tx_desc[last_index];
		last->buffer_addr=buffer_dma+length-4;
		last->length=4,last->checksum_offset=0,last->command=final_command;
		last->status=0,last->checksum_start=0,last->special=0;
		dma_sync_single_for_device(a->dma_dev,
			a->tx_desc_dma+last_index*sizeof(*last),sizeof(*last),
			DMA_BIDIRECTIONAL);
	}
	a->tx_next=(last_index+1)%E1000_RING_SIZE;
	a->tx_used+=needed;
	e1000_write(a,e1000_tx_reg(a,E1000_TDT,E1000_82542_TDT),a->tx_next);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	return 0;
}

static int e1000_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=E1000_ETH_MIN_MTU&&mtu<=E1000_ETH_MAX_MTU?0:EINVAL;
}

static int e1000_set_mac(net_device*dev,const void*address,size_t length){
	e1000_adapter*a=dev?*(e1000_adapter**)netdev_priv(dev):NULL;
	uintn_t flags;
	if(unlikely(!a||!address||length!=6||!ethernet_address_valid(address)))
		RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&a->ring_lock);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE))
		e1000_program_mac(a,address);
	spinlock_unlock_irqrestore(&a->ring_lock,flags);
	return 0;
}

static int e1000_set_rx_mode(net_device*dev,uint32_t flags){
	e1000_adapter*a=dev?*(e1000_adapter**)netdev_priv(dev):NULL;
	uint32_t rctl;
	uintn_t irq_flags;
	if(unlikely(!a))RET(ENODEV);
	irq_flags=spinlock_lock_irqsave(&a->ring_lock);
	if(__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
		rctl=e1000_read(a,E1000_RCTL);
		if(flags&NETDEV_F_PROMISC)rctl|=E1000_RCTL_UPE|E1000_RCTL_MPE;
		else rctl&=~E1000_RCTL_UPE;
		if(flags&NETDEV_F_ALLMULTI)rctl|=E1000_RCTL_MPE;
		else if(!(flags&NETDEV_F_MULTICAST))rctl&=~E1000_RCTL_MPE;
		e1000_write(a,E1000_RCTL,rctl);
	}
	spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
	return 0;
}

static const net_device_ops e1000_netdev_ops={
	.open=e1000_open,
	.stop=e1000_stop,
	.start_xmit=e1000_start_xmit,
	.set_mtu=e1000_set_mtu,
	.set_mac_address=e1000_set_mac,
	.set_rx_mode=e1000_set_rx_mode,
};

#define E1000_PCI_ID(_device,_type) {\
	.vendor=E1000_VENDOR_ID,.device=(_device),\
	.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID,.driver_data=(_type)\
}

static const struct pci_device_id e1000_pci_ids[]={
	E1000_PCI_ID(E1000_DEV_ID_82542,E1000_MAC_82542),
	E1000_PCI_ID(E1000_DEV_ID_82543GC_FIBER,E1000_MAC_82543),
	E1000_PCI_ID(E1000_DEV_ID_82543GC_COPPER,E1000_MAC_82543),
	E1000_PCI_ID(E1000_DEV_ID_82544EI_COPPER,E1000_MAC_82544),
	E1000_PCI_ID(E1000_DEV_ID_82544EI_FIBER,E1000_MAC_82544),
	E1000_PCI_ID(E1000_DEV_ID_82544GC_COPPER,E1000_MAC_82544),
	E1000_PCI_ID(E1000_DEV_ID_82544GC_LOM,E1000_MAC_82544),
	E1000_PCI_ID(E1000_DEV_ID_82540EM,E1000_MAC_82540),
	E1000_PCI_ID(E1000_DEV_ID_82540EM_LOM,E1000_MAC_82540),
	E1000_PCI_ID(E1000_DEV_ID_82540EP_LOM,E1000_MAC_82540),
	E1000_PCI_ID(E1000_DEV_ID_82540EP,E1000_MAC_82540),
	E1000_PCI_ID(E1000_DEV_ID_82540EP_LP,E1000_MAC_82540),
	E1000_PCI_ID(E1000_DEV_ID_82545EM_COPPER,E1000_MAC_82545),
	E1000_PCI_ID(E1000_DEV_ID_82545EM_FIBER,E1000_MAC_82545),
	E1000_PCI_ID(E1000_DEV_ID_82545GM_COPPER,E1000_MAC_82545_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82545GM_FIBER,E1000_MAC_82545_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82545GM_SERDES,E1000_MAC_82545_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82546EB_COPPER,E1000_MAC_82546),
	E1000_PCI_ID(E1000_DEV_ID_82546EB_FIBER,E1000_MAC_82546),
	E1000_PCI_ID(E1000_DEV_ID_82546EB_QUAD_COPPER,E1000_MAC_82546),
	E1000_PCI_ID(E1000_DEV_ID_82546GB_COPPER,E1000_MAC_82546_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82546GB_FIBER,E1000_MAC_82546_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82546GB_SERDES,E1000_MAC_82546_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82546GB_PCIE,E1000_MAC_82546_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82546GB_QUAD_COPPER,E1000_MAC_82546_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82546GB_QUAD_COPPER_KSP3,E1000_MAC_82546_REV3),
	E1000_PCI_ID(E1000_DEV_ID_82541EI,E1000_MAC_82541),
	E1000_PCI_ID(E1000_DEV_ID_82541EI_MOBILE,E1000_MAC_82541),
	E1000_PCI_ID(E1000_DEV_ID_82541ER_LOM,E1000_MAC_82541),
	E1000_PCI_ID(E1000_DEV_ID_82541ER,E1000_MAC_82541_REV2),
	E1000_PCI_ID(E1000_DEV_ID_82541GI,E1000_MAC_82541_REV2),
	E1000_PCI_ID(E1000_DEV_ID_82541GI_MOBILE,E1000_MAC_82541_REV2),
	E1000_PCI_ID(E1000_DEV_ID_82541GI_LF,E1000_MAC_82541_REV2),
	E1000_PCI_ID(E1000_DEV_ID_82547EI,E1000_MAC_82547),
	E1000_PCI_ID(E1000_DEV_ID_82547EI_MOBILE,E1000_MAC_82547),
	E1000_PCI_ID(E1000_DEV_ID_82547GI,E1000_MAC_82547_REV2),
	E1000_PCI_ID(E1000_DEV_ID_INTEL_CE4100_GBE,E1000_MAC_CE4100),
	{},
};

static int e1000_probe(pci_dev*pdev,const struct pci_device_id*id){
	e1000_adapter*a=NULL;
	net_device*netdev=NULL;
	uint8_t mac[6];
	int count,r;
	if(unlikely(!pdev||!id||!irq_is_ready()))RET(EPROBE_DEFER);
	if(!(a=zalloc(sizeof(*a))))RET(ENOMEM);
	a->pdev=pdev,a->irq=-1;
	spinlock_init(&a->ring_lock);
	a->worker_wait=(wait_queue)wait_queue_initiator("e1000-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if(!(pdev->resource[E1000_BAR].flags&PCI_RESOURCE_MEM)||
	   pci_resource_len(pdev,E1000_BAR)<E1000_MMIO_MIN||
	   !(a->hw_addr=pci_iomap(pdev,E1000_BAR))){r=ENODEV;goto disable;}
	a->mmio_size=pci_resource_len(pdev,E1000_BAR);
	a->dma_dev=pdev->bus&&pdev->bus->domain&&pdev->bus->domain->host?
		pdev->bus->domain->host->dev:NULL;
	if((r=e1000_identify(a,id->driver_data))!=0)goto disable;
	pci_set_master(pdev);
	if((r=e1000_reset(a))!=0)goto disable;
	r=e1000_read_mac(a,mac);
	if(r==EILSEQ){
		log_warn("%s: EEPROM checksum invalid, using valid station address",pdev->name);
		r=0;
	}
	if(r!=0)goto disable;
	count=pci_alloc_irq_vectors(pdev,1,1,
		PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){r=count?:ENOSPC;goto disable;}
	a->irq_vector_allocated=true;
	a->irq=pci_irq_vector(pdev,0);
	if(a->irq<0){r=ENXIO;goto vectors;}
	if(!(netdev=netdev_alloc(sizeof(e1000_adapter*),"eth%d",
		&e1000_netdev_ops))){r=ENOMEM;goto vectors;}
	*(e1000_adapter**)netdev_priv(netdev)=a;
	netdev->parent=a->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=E1000_ETH_MAX_MTU;
	netdev->tx_queue_len=E1000_RING_SIZE-1;
	a->netdev=netdev;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0||
	   (r=netdev_register(netdev))!=0)goto netdev;
	pci_set_drvdata(pdev,a);
	(void)netdev_set_carrier(netdev,false);
	if((r=netdev_set_up(netdev,true))!=0)goto registered;
	log_info("%s: Intel 8254x %s at BAR0=%p irq %d, %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,e1000_read(a,E1000_STATUS)&E1000_STATUS_PCIX_MODE?
		"PCI-X":"PCI",a->hw_addr,a->irq,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
	return 0;
registered:
	pci_set_drvdata(pdev,NULL);
	(void)netdev_unregister(netdev);
netdev:
	a->netdev=NULL;
	netdev_put(netdev);
vectors:
	pci_free_irq_vectors(pdev);
	a->irq_vector_allocated=false;
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(a);
	return r;
}

static void e1000_remove(pci_dev*pdev){
	e1000_adapter*a=pci_get_drvdata(pdev);
	if(!a)return;
	__atomic_store_n(&a->removing,true,__ATOMIC_RELEASE);
	if(a->netdev&&a->netdev->registered)(void)netdev_unregister(a->netdev);
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(a->irq_vector_allocated)pci_free_irq_vectors(pdev);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(a->netdev)netdev_put(a->netdev);
	free(a);
}

static pci_driver e1000_driver={
	.name="e1000",
	.id_table=e1000_pci_ids,
	.probe=e1000_probe,
	.remove=e1000_remove,
};

REGISTER_PCI_DRIVER(e1000_driver);
