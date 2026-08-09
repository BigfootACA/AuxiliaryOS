/*
 * Intel e1000e PCIe network device for AuxiliaryOS.
 *
 * RX protocol delivery runs in a kernel task.  The IRQ handler only consumes
 * the read-to-clear cause register, reclaims TX descriptors, and wakes RX.
 */

#define TAG "e1000e"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/dma.h>
#include<kernel/ethernet.h>
#include<kernel/irq.h>
#include<kernel/log.h>
#include<kernel/netdevice.h>
#include<kernel/pci.h>
#include<kernel/task.h>
#include<platform.h>
#include"e1000e.h"
#include"e1000e_regs.h"

#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
#define e1000e_le16(v) __builtin_bswap16((uint16_t)(v))
#define e1000e_le64(v) __builtin_bswap64((uint64_t)(v))
#else
#define e1000e_le16(v) ((uint16_t)(v))
#define e1000e_le64(v) ((uint64_t)(v))
#endif

static e1000e_priv*e1000e_from_netdev(net_device*dev){
	e1000e_priv**slot=dev?netdev_priv(dev):NULL;
	return slot?*slot:NULL;
}

static void e1000e_stat_error(e1000e_priv*priv,bool receive){
	if(unlikely(!priv||!priv->netdev))return;
	spinlock_lock(&priv->netdev->lock);
	if(receive)priv->netdev->stats.rx_errors++;
	else priv->netdev->stats.tx_errors++;
	spinlock_unlock(&priv->netdev->lock);
}

static void e1000e_free_dma(e1000e_priv*priv){
	const size_t rx_desc_bytes=E1000E_RX_RING_SIZE*sizeof(*priv->rx_ring);
	const size_t tx_desc_bytes=E1000E_TX_RING_SIZE*sizeof(*priv->tx_ring);
	const size_t rx_buffer_bytes=E1000E_RX_RING_SIZE*E1000E_BUFFER_SIZE;
	const size_t tx_buffer_bytes=E1000E_TX_RING_SIZE*E1000E_BUFFER_SIZE;
	if(priv->tx_buffers)dma_free_coherent(priv->dma_dev,tx_buffer_bytes,
		priv->tx_buffers,priv->tx_buffers_dma);
	if(priv->rx_buffers)dma_free_coherent(priv->dma_dev,rx_buffer_bytes,
		priv->rx_buffers,priv->rx_buffers_dma);
	if(priv->tx_ring)dma_free_coherent(priv->dma_dev,tx_desc_bytes,
		priv->tx_ring,priv->tx_ring_dma);
	if(priv->rx_ring)dma_free_coherent(priv->dma_dev,rx_desc_bytes,
		priv->rx_ring,priv->rx_ring_dma);
	priv->rx_ring=NULL,priv->tx_ring=NULL;
	priv->rx_buffers=NULL,priv->tx_buffers=NULL;
}

static int e1000e_alloc_dma(e1000e_priv*priv){
	const size_t rx_desc_bytes=E1000E_RX_RING_SIZE*sizeof(*priv->rx_ring);
	const size_t tx_desc_bytes=E1000E_TX_RING_SIZE*sizeof(*priv->tx_ring);
	const size_t rx_buffer_bytes=E1000E_RX_RING_SIZE*E1000E_BUFFER_SIZE;
	const size_t tx_buffer_bytes=E1000E_TX_RING_SIZE*E1000E_BUFFER_SIZE;
	priv->rx_ring=dma_alloc_coherent(
		priv->dma_dev,rx_desc_bytes,&priv->rx_ring_dma
	);
	priv->tx_ring=dma_alloc_coherent(
		priv->dma_dev,tx_desc_bytes,&priv->tx_ring_dma
	);
	priv->rx_buffers=dma_alloc_coherent(
		priv->dma_dev,rx_buffer_bytes,&priv->rx_buffers_dma
	);
	priv->tx_buffers=dma_alloc_coherent(
		priv->dma_dev,tx_buffer_bytes,&priv->tx_buffers_dma
	);
	if(!priv->rx_ring||!priv->tx_ring||!priv->rx_buffers||!priv->tx_buffers){
		e1000e_free_dma(priv);
		RET(ENOMEM);
	}
	if((priv->rx_ring_dma&0x7fU)||(priv->tx_ring_dma&0x7fU)){
		e1000e_free_dma(priv);
		RET(EFAULT);
	}
	return 0;
}

static void e1000e_init_rings(e1000e_priv*priv){
	const size_t rx_desc_bytes=E1000E_RX_RING_SIZE*sizeof(*priv->rx_ring);
	const size_t tx_desc_bytes=E1000E_TX_RING_SIZE*sizeof(*priv->tx_ring);
	const size_t rx_buffer_bytes=E1000E_RX_RING_SIZE*E1000E_BUFFER_SIZE;
	const size_t tx_buffer_bytes=E1000E_TX_RING_SIZE*E1000E_BUFFER_SIZE;
	memzero(priv->rx_ring,rx_desc_bytes);
	memzero(priv->tx_ring,tx_desc_bytes);
	memzero(priv->rx_buffers,rx_buffer_bytes);
	memzero(priv->tx_buffers,tx_buffer_bytes);
	for(unsigned i=0;i<E1000E_RX_RING_SIZE;i++)
		priv->rx_ring[i].address=e1000e_le64(
			priv->rx_buffers_dma+(dma_addr_t)i*E1000E_BUFFER_SIZE
		);
	for(unsigned i=0;i<E1000E_TX_RING_SIZE;i++)
		priv->tx_ring[i].address=e1000e_le64(
			priv->tx_buffers_dma+(dma_addr_t)i*E1000E_BUFFER_SIZE
		);
	priv->rx_next=priv->tx_head=priv->tx_tail=priv->tx_used=0;
	dma_sync_single_for_device(priv->dma_dev,priv->rx_buffers_dma,
		rx_buffer_bytes,DMA_FROM_DEVICE);
	dma_sync_single_for_device(priv->dma_dev,priv->tx_buffers_dma,
		tx_buffer_bytes,DMA_TO_DEVICE);
	dma_sync_single_for_device(priv->dma_dev,priv->rx_ring_dma,
		rx_desc_bytes,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(priv->dma_dev,priv->tx_ring_dma,
		tx_desc_bytes,DMA_BIDIRECTIONAL);
}

static void e1000e_set_rx_filter_locked(e1000e_priv*priv,uint32_t flags){
	uint32_t rctl=e1000e_read(priv,E1000E_RCTL);
	rctl&=~(E1000E_RCTL_UPE|E1000E_RCTL_MPE);
	if(flags&NETDEV_F_PROMISC)rctl|=E1000E_RCTL_UPE|E1000E_RCTL_MPE;
	else if(flags&(NETDEV_F_ALLMULTI|NETDEV_F_MULTICAST))rctl|=E1000E_RCTL_MPE;
	e1000e_write(priv,E1000E_RCTL,rctl);
}

static void e1000e_configure_rings(e1000e_priv*priv){
	uint32_t rfctl,rctl,tctl;
	e1000e_hw_stop(priv);
	e1000e_init_rings(priv);
	for(unsigned i=0;i<128;i++)e1000e_write(priv,E1000E_MTA+i*4U,0);
	e1000e_write(priv,E1000E_RDBAL,(uint32_t)priv->rx_ring_dma);
	e1000e_write(priv,E1000E_RDBAH,(uint32_t)(priv->rx_ring_dma>>32));
	e1000e_write(priv,E1000E_RDLEN,
		E1000E_RX_RING_SIZE*sizeof(*priv->rx_ring));
	e1000e_write(priv,E1000E_RDH,0);
	e1000e_write(priv,E1000E_RDT,E1000E_RX_RING_SIZE-1U);
	e1000e_write(priv,E1000E_TDBAL,(uint32_t)priv->tx_ring_dma);
	e1000e_write(priv,E1000E_TDBAH,(uint32_t)(priv->tx_ring_dma>>32));
	e1000e_write(priv,E1000E_TDLEN,
		E1000E_TX_RING_SIZE*sizeof(*priv->tx_ring));
	e1000e_write(priv,E1000E_TDH,0);
	e1000e_write(priv,E1000E_TDT,0);
	e1000e_write(priv,E1000E_TIPG,8U|(8U<<10)|(6U<<20));
	e1000e_write(priv,E1000E_TIDV,0);
	e1000e_write(priv,E1000E_TADV,0);
	e1000e_write(priv,E1000E_RDTR,0);
	e1000e_write(priv,E1000E_RADV,0);
	e1000e_write(priv,E1000E_ITR,2000U);
	/* Legacy descriptors require RFCTL.EXTEN to be clear. */
	rfctl=e1000e_read(priv,E1000E_RFCTL)&~BIT(15);
	if(priv->pdev->irq_mode==PCI_IRQ_MSIX)rfctl|=BIT(12);
	e1000e_write(priv,E1000E_RFCTL,rfctl);
	e1000e_write(priv,E1000E_RXCSUM,0);
	rctl=E1000E_RCTL_BAM|E1000E_RCTL_SECRC;
	tctl=E1000E_TCTL_PSP|E1000E_TCTL_RTLC|
		E1000E_TCTL_CT(15)|E1000E_TCTL_COLD(64);
	e1000e_write(priv,E1000E_RCTL,rctl);
	e1000e_write(priv,E1000E_TCTL,tctl);
	e1000e_set_rx_filter_locked(priv,priv->netdev->flags);
	if(priv->pdev->irq_mode==PCI_IRQ_MSIX){
		/* 82574 IVAR bytes: RXQ0, TXQ0, and other all use vector 0. */
		e1000e_write(priv,E1000E_IVAR,0x80000000U|
			((uint32_t)E1000E_IVAR_VALID<<16)|
			((uint32_t)E1000E_IVAR_VALID<<8)|E1000E_IVAR_VALID);
		priv->irq_mask=E1000E_MSIX_IRQ_MASK;
	}else priv->irq_mask=E1000E_LEGACY_IRQ_MASK;
	(void)e1000e_read(priv,E1000E_STATUS);
}

static void e1000e_tx_reclaim_locked(e1000e_priv*priv){
	while(priv->tx_used){
		unsigned index=priv->tx_tail;
		e1000e_tx_desc*desc=&priv->tx_ring[index];
		dma_sync_single_for_cpu(priv->dma_dev,
			priv->tx_ring_dma+index*sizeof(*desc),sizeof(*desc),
			DMA_BIDIRECTIONAL);
		if(!(desc->status&E1000E_TXD_STAT_DD))break;
		if(desc->status&(E1000E_TXD_STAT_EC|E1000E_TXD_STAT_LC|
		   E1000E_TXD_STAT_TU))e1000e_stat_error(priv,false);
		desc->length=0,desc->command=0,desc->status=0;
		dma_sync_single_for_device(priv->dma_dev,
			priv->tx_ring_dma+index*sizeof(*desc),sizeof(*desc),
			DMA_BIDIRECTIONAL);
		priv->tx_tail=(index+1U)%E1000E_TX_RING_SIZE;
		priv->tx_used--;
	}
}

static bool e1000e_rx_ready_locked(e1000e_priv*priv){
	e1000e_rx_desc*desc=&priv->rx_ring[priv->rx_next];
	dma_sync_single_for_cpu(priv->dma_dev,
		priv->rx_ring_dma+priv->rx_next*sizeof(*desc),sizeof(*desc),
		DMA_BIDIRECTIONAL);
	return (desc->status&E1000E_RXD_STAT_DD)!=0;
}

static int e1000e_rx_worker(void*arg){
	e1000e_priv*priv=arg;
	uint8_t packet[E1000E_BUFFER_SIZE];
	for(;;){
		uint8_t status,errors;
		uint16_t length;
		unsigned index;
		bool valid,deliver;
		uintn_t flags=spinlock_lock_irqsave(&priv->state_lock);
		while(!priv->stopping&&(!priv->opened||
		      (!priv->rx_pending&&!e1000e_rx_ready_locked(priv)))){
			int r=wait_queue_wait_guarded_irqsave(
				&priv->rx_wait,&priv->state_lock,&flags
			);
			if(r){
				spinlock_unlock_irqrestore(&priv->state_lock,flags);
				return r;
			}
		}
		if(priv->stopping){
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
			break;
		}
		priv->rx_pending=false;
		if(!e1000e_rx_ready_locked(priv)){
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
			continue;
		}
		index=priv->rx_next;
		status=priv->rx_ring[index].status;
		errors=priv->rx_ring[index].errors;
		length=e1000e_le16(priv->rx_ring[index].length);
		priv->rx_active=true;
		spinlock_unlock_irqrestore(&priv->state_lock,flags);

		dma_sync_single_for_cpu(priv->dma_dev,
			priv->rx_buffers_dma+(dma_addr_t)index*E1000E_BUFFER_SIZE,
			E1000E_BUFFER_SIZE,DMA_FROM_DEVICE);
		valid=(status&E1000E_RXD_STAT_EOP)&&
			!(errors&E1000E_RXD_ERR_FRAME)&&length>=ETH_HLEN&&
			length<=E1000E_BUFFER_SIZE;
		if(valid)memcpy(packet,
			priv->rx_buffers+index*E1000E_BUFFER_SIZE,length);

		flags=spinlock_lock_irqsave(&priv->state_lock);
		dma_sync_single_for_device(priv->dma_dev,
			priv->rx_buffers_dma+(dma_addr_t)index*E1000E_BUFFER_SIZE,
			E1000E_BUFFER_SIZE,DMA_FROM_DEVICE);
		priv->rx_ring[index].length=0;
		priv->rx_ring[index].checksum=0;
		priv->rx_ring[index].status=0;
		priv->rx_ring[index].errors=0;
		priv->rx_ring[index].special=0;
		dma_sync_single_for_device(priv->dma_dev,
			priv->rx_ring_dma+index*sizeof(*priv->rx_ring),
			sizeof(*priv->rx_ring),DMA_BIDIRECTIONAL);
		priv->rx_next=(index+1U)%E1000E_RX_RING_SIZE;
		deliver=priv->opened;
		if(deliver)e1000e_write(priv,E1000E_RDT,index);
		priv->rx_active=false;
		wait_queue_wake_all(&priv->state_wait);
		spinlock_unlock_irqrestore(&priv->state_lock,flags);

		if(valid&&deliver){
			int r=ethernet_receive(priv->netdev,packet,length);
			if(r&&r!=EHOSTUNREACH)e1000e_stat_error(priv,true);
		}else if(!valid)e1000e_stat_error(priv,true);
	}
	return 0;
}

static bool e1000e_interrupt(unsigned irq,void*arg){
	e1000e_priv*priv=arg;
	uint32_t cause,known;
	uintn_t flags;
	bool claim;
	(void)irq;
	if(unlikely(!priv))return false;
	__atomic_add_fetch(&priv->irq_active,1,__ATOMIC_ACQUIRE);
	if(__atomic_load_n(&priv->removing,__ATOMIC_ACQUIRE)||
	   !__atomic_load_n(&priv->opened,__ATOMIC_ACQUIRE)){
		claim=priv->pdev->irq_mode==PCI_IRQ_MSIX;
		__atomic_sub_fetch(&priv->irq_active,1,__ATOMIC_RELEASE);
		return claim;
	}
	/* ICR is read-to-clear: consume it exactly once per interrupt. */
	cause=e1000e_read(priv,E1000E_ICR);
	known=cause&(E1000E_LEGACY_IRQ_MASK|E1000E_MSIX_IRQ_MASK);
	claim=known||(cause&E1000E_ICR_ASSERTED)||
		priv->pdev->irq_mode==PCI_IRQ_MSIX;
	if(known){
		flags=spinlock_lock_irqsave(&priv->state_lock);
		if(priv->opened){
			if(cause&(E1000E_ICR_TXDW|E1000E_ICR_TXQ0))
				e1000e_tx_reclaim_locked(priv);
			if(cause&(E1000E_ICR_RXT0|E1000E_ICR_RXDMT0|
			   E1000E_ICR_RXQ0)){
				priv->rx_pending=true;
				wait_queue_wake_all(&priv->rx_wait);
			}
		}
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		if(cause&(E1000E_ICR_RXO|E1000E_ICR_RXSEQ))
			e1000e_stat_error(priv,true);
		if(cause&(E1000E_ICR_LSC|E1000E_ICR_OTHER))
			e1000e_update_link(priv);
	}
	__atomic_sub_fetch(&priv->irq_active,1,__ATOMIC_RELEASE);
	return claim;
}

static int e1000e_open(net_device*dev){
	e1000e_priv*priv=e1000e_from_netdev(dev);
	uintn_t flags;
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
		if(r){spinlock_unlock_irqrestore(&priv->state_lock,flags);return r;}
	}
	e1000e_configure_rings(priv);
	e1000e_write_mac(priv,dev->dev_addr);
	(void)e1000e_phy_restart(priv);
	if((r=irq_register(priv->irq,e1000e_interrupt,priv,"e1000e"))!=0){
		e1000e_hw_stop(priv);
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		return r;
	}
	priv->irq_claimed=true;
	__atomic_store_n(&priv->opened,true,__ATOMIC_RELEASE);
	(void)e1000e_read(priv,E1000E_ICR);
	irq_enable(priv->irq);
	e1000e_write(priv,E1000E_RCTL,
		e1000e_read(priv,E1000E_RCTL)|E1000E_RCTL_EN);
	e1000e_write(priv,E1000E_TCTL,
		e1000e_read(priv,E1000E_TCTL)|E1000E_TCTL_EN);
	e1000e_write(priv,E1000E_IMS,priv->irq_mask);
	(void)e1000e_read(priv,E1000E_STATUS);
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	e1000e_update_link(priv);
	return 0;
}

static int e1000e_stop(net_device*dev){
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
		if(r)break;
	}
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int e1000e_start_xmit(
	net_device*dev,const void*packet,size_t length
){
	e1000e_priv*priv=e1000e_from_netdev(dev);
	e1000e_tx_desc*desc;
	unsigned index;
	uintn_t flags;
	if(unlikely(!priv||!packet||length<ETH_HLEN||
	   length>(size_t)dev->mtu+ETH_HLEN||length>E1000E_BUFFER_SIZE))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(!priv->opened){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		RET(ENETDOWN);
	}
	e1000e_tx_reclaim_locked(priv);
	if(priv->tx_used>=E1000E_TX_RING_SIZE-1U){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		RET(ENOSPC);
	}
	index=priv->tx_head,desc=&priv->tx_ring[index];
	memcpy(priv->tx_buffers+index*E1000E_BUFFER_SIZE,packet,length);
	dma_sync_single_for_device(priv->dma_dev,
		priv->tx_buffers_dma+(dma_addr_t)index*E1000E_BUFFER_SIZE,
		length,DMA_TO_DEVICE);
	desc->length=e1000e_le16((uint16_t)length);
	desc->checksum_offset=0;
	desc->command=E1000E_TXD_CMD_EOP|E1000E_TXD_CMD_IFCS|E1000E_TXD_CMD_RS;
	desc->status=0,desc->checksum_start=0,desc->special=0;
	dma_sync_single_for_device(priv->dma_dev,
		priv->tx_ring_dma+index*sizeof(*desc),sizeof(*desc),
		DMA_BIDIRECTIONAL);
	priv->tx_head=(index+1U)%E1000E_TX_RING_SIZE;
	priv->tx_used++;
	mem_barrier();
	e1000e_write(priv,E1000E_TDT,priv->tx_head);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	return 0;
}

static int e1000e_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=ETH_MIN_MTU&&mtu<=ETH_DATA_LEN?0:EINVAL;
}

static int e1000e_set_mac(
	net_device*dev,const void*address,size_t length
){
	e1000e_priv*priv=e1000e_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!priv||!address||length!=ETH_ALEN||
	   !ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	memcpy(priv->mac,address,ETH_ALEN);
	e1000e_write_mac(priv,address);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	return 0;
}

static int e1000e_set_rx_mode(net_device*dev,uint32_t mode){
	e1000e_priv*priv=e1000e_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!priv))RET(ENODEV);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	e1000e_set_rx_filter_locked(priv,mode);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	return 0;
}

static const net_device_ops e1000e_netdev_ops={
	.open=e1000e_open,
	.stop=e1000e_stop,
	.start_xmit=e1000e_start_xmit,
	.set_mtu=e1000e_set_mtu,
	.set_mac_address=e1000e_set_mac,
	.set_rx_mode=e1000e_set_rx_mode,
};

static struct device*e1000e_dma_device(pci_dev*pdev){
	return pdev&&pdev->bus&&pdev->bus->domain&&pdev->bus->domain->host?
		pdev->bus->domain->host->dev:NULL;
}

static void e1000e_local_mac(pci_dev*pdev,uint8_t mac[ETH_ALEN]){
	uint8_t bus=pdev->bus?pdev->bus->number:0;
	mac[0]=0x02,mac[1]=0x80,mac[2]=0x86;
	mac[3]=(uint8_t)(pdev->device>>8);
	mac[4]=(uint8_t)pdev->device;
	mac[5]=bus^pdev->devfn;
}

int e1000e_probe(pci_dev*pdev,const struct pci_device_id*id){
	e1000e_priv*priv=NULL;
	net_device*netdev=NULL;
	unsigned irq_flags=PCI_IRQ_MSI|PCI_IRQ_LEGACY;
	int count,r;
	if(unlikely(!pdev||!id))RET(EINVAL);
	if(unlikely(!irq_is_ready()))RET(EPROBE_DEFER);
	if((id->driver_data&E1000E_ID_FAMILY_MASK)>E1000E_PCH_PTP)
		RET(ENODEV);
	if(unlikely(!(priv=zalloc(sizeof(*priv)))))RET(ENOMEM);
	priv->pdev=pdev,priv->irq=-1;
	priv->info=e1000e_info_for_family((e1000e_mac_family)
		(id->driver_data&E1000E_ID_FAMILY_MASK));
	if(!priv->info){r=ENODEV;goto fail;}
	priv->quirks=priv->info->flags;
	if(id->driver_data&E1000E_ID_SERDES)priv->quirks|=E1000E_INFO_SERDES;
	priv->dma_dev=e1000e_dma_device(pdev);
	spinlock_init(&priv->state_lock);
	priv->rx_wait=(wait_queue)wait_queue_initiator("e1000e-rx");
	priv->state_wait=(wait_queue)wait_queue_initiator("e1000e-state");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if(!(pdev->resource[0].flags&PCI_RESOURCE_MEM)||
	   pci_resource_len(pdev,0)<E1000E_MMIO_MIN_SIZE||
	   !(priv->hw_addr=pci_iomap(pdev,0))){r=ENODEV;goto disable;}
	pci_set_master(pdev);
	if((r=e1000e_hw_reset(priv))!=0)goto disable;
	r=e1000e_read_mac(priv,priv->mac);
	if(r||!ethernet_address_valid(priv->mac)){
		e1000e_local_mac(pdev,priv->mac);
		e1000e_write_mac(priv,priv->mac);
		log_warn("%s: NVM/RAR MAC unavailable, using local address",pdev->name);
		r=0;
	}else if(!priv->nvm_valid)
		log_warn("%s: NVM checksum unavailable; using valid RAR address",pdev->name);
	if((r=e1000e_alloc_dma(priv))!=0)goto disable;
	if(priv->quirks&E1000E_INFO_MSIX_IVAR)irq_flags|=PCI_IRQ_MSIX;
	count=pci_alloc_irq_vectors(pdev,1,1,irq_flags);
	if(count!=1){r=count?:ENOSPC;goto dma;}
	priv->vectors_allocated=true;
	priv->irq=pci_irq_vector(pdev,0);
	if(priv->irq<0){r=ENXIO;goto vectors;}
	if(unlikely(!(netdev=netdev_alloc(
		sizeof(e1000e_priv*),"eth%d",&e1000e_netdev_ops
	)))){r=ENOMEM;goto vectors;}
	*(e1000e_priv**)netdev_priv(netdev)=priv;
	priv->netdev=netdev;
	netdev->parent=priv->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=ETH_DATA_LEN;
	netdev->tx_queue_len=E1000E_TX_RING_SIZE-1U;
	if((r=netdev_set_address(netdev,priv->mac,ETH_ALEN))!=0||
	   (r=netdev_register(netdev))!=0)goto netdev;
	pci_set_drvdata(pdev,priv);
	if(unlikely(!(priv->rx_worker=task_create_kernel_ex(
		"e1000e-rx",e1000e_rx_worker,priv,TASK_PRIORITY_DEFAULT,false
	)))){r=errno?:ENOMEM;goto registered;}
	if((r=task_start(priv->rx_worker))!=0){
		task_free(priv->rx_worker),priv->rx_worker=NULL;
		goto registered;
	}
	if((r=netdev_set_up(netdev,true))!=0)goto worker;
	log_info("%s: Intel %s at BAR0=%p irq %d (%s), "
		"%02x:%02x:%02x:%02x:%02x:%02x",netdev->name,
		priv->info->name,priv->hw_addr,priv->irq,
		pdev->irq_mode==PCI_IRQ_MSIX?"MSI-X":
		pdev->irq_mode==PCI_IRQ_MSI?"MSI":"INTx",
		priv->mac[0],priv->mac[1],priv->mac[2],priv->mac[3],
		priv->mac[4],priv->mac[5]);
	return 0;
worker:
	spinlock_lock(&priv->state_lock);
	priv->stopping=true;
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock(&priv->state_lock);
	(void)task_join(priv->rx_worker,NULL);
	priv->rx_worker=NULL;
registered:
	pci_set_drvdata(pdev,NULL);
	if(netdev->registered)(void)netdev_unregister(netdev);
netdev:
	priv->netdev=NULL;
	netdev_put(netdev);
vectors:
	pci_free_irq_vectors(pdev);
	priv->vectors_allocated=false;
dma:
	e1000e_free_dma(priv);
disable:
	e1000e_hw_stop(priv);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(priv);
	return r;
}

void e1000e_remove(pci_dev*pdev){
	e1000e_priv*priv=pci_get_drvdata(pdev);
	if(!priv)return;
	__atomic_store_n(&priv->removing,true,__ATOMIC_RELEASE);
	if(priv->netdev&&priv->netdev->registered)
		(void)netdev_set_up(priv->netdev,false);
	while(__atomic_load_n(&priv->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	spinlock_lock(&priv->state_lock);
	priv->stopping=true;
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock(&priv->state_lock);
	if(priv->rx_worker)(void)task_join(priv->rx_worker,NULL);
	priv->rx_worker=NULL;
	if(priv->netdev&&priv->netdev->registered)
		(void)netdev_unregister(priv->netdev);
	e1000e_hw_stop(priv);
	if(priv->vectors_allocated)pci_free_irq_vectors(pdev);
	e1000e_free_dma(priv);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(priv->netdev)netdev_put(priv->netdev);
	free(priv);
}
