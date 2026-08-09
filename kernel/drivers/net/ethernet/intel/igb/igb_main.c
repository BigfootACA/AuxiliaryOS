/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Intel igb PCI Ethernet driver for AuxiliaryOS.  The current netdevice and
 * PCI interrupt ABIs expose one software TX queue and one interrupt vector,
 * so one hardware queue pair is active.  Family queue limits and queue-indexed
 * register programming are retained for a future multiqueue netdevice ABI.
 */

#define TAG "igb"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include"igb.h"
#include<linux/if_ether.h>
#include<net/if_arp.h>
#include<kernel/dma.h>
#include<kernel/driver.h>
#include<kernel/ethernet.h>
#include<kernel/irq.h>
#include<kernel/kernel.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/netdevice.h>
#include<kernel/pci.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/task.h>
#include<platform.h>

static_assert(sizeof(igb_rx_desc)==16,"igb RX descriptor size mismatch");
static_assert(sizeof(igb_tx_desc)==16,"igb TX descriptor size mismatch");
static_assert((IGB_RING_SIZE*sizeof(igb_rx_desc))%128==0,
	"igb ring length must be 128-byte aligned");

static uint16_t igb_cpu_to_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static uint32_t igb_cpu_to_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint64_t igb_cpu_to_le64(uint64_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

static uint16_t igb_le16_to_cpu(uint16_t value){return igb_cpu_to_le16(value);}
static uint32_t igb_le32_to_cpu(uint32_t value){return igb_cpu_to_le32(value);}

static inline uint32_t igb_read(igb_adapter*adapter,unsigned reg){
	return mmio_read32(adapter->io+reg);
}

static inline void igb_write(igb_adapter*adapter,unsigned reg,uint32_t value){
	mmio_write32(adapter->io+reg,value);
}

static void igb_flush(igb_adapter*adapter){(void)igb_read(adapter,IGB_REG_STATUS);}

static device*igb_dma_device(pci_dev*pdev){
	if(!pdev||!pdev->bus||!pdev->bus->domain||!pdev->bus->domain->host)
		return NULL;
	return pdev->bus->domain->host->dev;
}

static void igb_core_irq_disable(igb_adapter*adapter){
	/* INTx may be shared; masking the device is sufficient in that mode. */
	if(adapter->pdev->irq_mode!=PCI_IRQ_LEGACY)irq_disable(adapter->irq);
}

static void igb_irq_hw_disable(igb_adapter*adapter){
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

static int igb_hw_reset(igb_adapter*adapter){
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
	if(igb_wait_autoread(adapter)!=0)
		log_warn("igb: %s NVM auto-read did not signal completion",
			adapter->pdev->name);
	ctrl=igb_read(adapter,IGB_REG_CTRL_EXT)|IGB_CTRL_EXT_DRV_LOAD;
	igb_write(adapter,IGB_REG_CTRL_EXT,ctrl);
	igb_irq_hw_disable(adapter);
	return 0;
}

static int igb_nvm_read(igb_adapter*adapter,uint16_t offset,uint16_t*value){
	uint32_t command,result;
	if(unlikely(!adapter||!value))return EINVAL;
	command=IGB_EERD_START|((uint32_t)offset<<IGB_EERD_ADDR_SHIFT);
	igb_write(adapter,IGB_REG_EERD,command);
	for(unsigned i=0;i<IGB_NVM_POLL_LIMIT;i++){
		result=igb_read(adapter,IGB_REG_EERD);
		if(result&IGB_EERD_DONE){
			*value=(uint16_t)(result>>IGB_EERD_DATA_SHIFT);
			return 0;
		}
		cpu_relax();
	}
	return ETIMEDOUT;
}

static bool igb_read_rar_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]){
	uint32_t low=igb_read(adapter,IGB_REG_RAL(0));
	uint32_t high=igb_read(adapter,IGB_REG_RAH(0));
	mac[0]=(uint8_t)low,mac[1]=(uint8_t)(low>>8);
	mac[2]=(uint8_t)(low>>16),mac[3]=(uint8_t)(low>>24);
	mac[4]=(uint8_t)high,mac[5]=(uint8_t)(high>>8);
	/* RAR0 is populated by NVM auto-read; Linux also trusts its address bytes. */
	return ethernet_address_valid(mac);
}

static bool igb_read_nvm_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]){
	uint16_t word;
	for(unsigned i=0;i<3;i++){
		if(igb_nvm_read(adapter,(uint16_t)i,&word)!=0)return false;
		mac[2*i]=(uint8_t)word,mac[2*i+1]=(uint8_t)(word>>8);
	}
	return ethernet_address_valid(mac);
}

static void igb_make_local_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]){
	mac[0]=0x02,mac[1]=0x80,mac[2]=0x86;
	mac[3]=(uint8_t)(adapter->pdev->device>>8);
	mac[4]=(uint8_t)adapter->pdev->device;
	mac[5]=(uint8_t)((adapter->pdev->bus?adapter->pdev->bus->number:0)^
		adapter->pdev->devfn);
}

static void igb_read_mac(igb_adapter*adapter,uint8_t mac[ETH_ALEN]){
	if(igb_read_rar_mac(adapter,mac)||igb_read_nvm_mac(adapter,mac))return;
	igb_make_local_mac(adapter,mac);
	log_warn("igb: %s has no valid RAR/NVM MAC; using a local address",
		adapter->pdev->name);
}

static void igb_write_mac(igb_adapter*adapter,const uint8_t mac[ETH_ALEN]){
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	uint32_t high=(uint32_t)mac[4]|((uint32_t)mac[5]<<8)|IGB_RAH_AV;
	igb_write(adapter,IGB_REG_RAL(0),low);
	igb_write(adapter,IGB_REG_RAH(0),high);
	igb_flush(adapter);
}

static igb_media_type igb_detect_media(igb_adapter*adapter){
	uint32_t mode=igb_read(adapter,IGB_REG_CTRL_EXT)&IGB_CTRL_EXT_LINK_MASK;
	if(mode==IGB_CTRL_EXT_LINK_SGMII)return IGB_MEDIA_SGMII;
	if(mode==IGB_CTRL_EXT_LINK_SERDES||mode==IGB_CTRL_EXT_LINK_KX)
		return IGB_MEDIA_SERDES;
	return adapter->info->media;
}

static int igb_mdic_wait(igb_adapter*adapter,uint32_t*result){
	for(unsigned i=0;i<IGB_MDIC_POLL_LIMIT;i++){
		uint32_t value=igb_read(adapter,IGB_REG_MDIC);
		if(value&IGB_MDIC_READY){
			if(result)*result=value;
			return value&IGB_MDIC_ERROR?-EIO:0;
		}
		cpu_relax();
	}
	return -ETIMEDOUT;
}

static int igb_mdio_read(mii_bus*bus,int addr,int reg){
	igb_adapter*adapter=bus?bus->private:NULL;
	uint32_t command,result;
	int r;
	if(!adapter||addr<0||addr>=PHY_MAX_ADDR||reg<0||reg>31)return -EINVAL;
	command=IGB_MDIC_OP_READ|((uint32_t)addr<<IGB_MDIC_PHY_SHIFT)|
		((uint32_t)reg<<IGB_MDIC_REG_SHIFT);
	igb_write(adapter,IGB_REG_MDIC,command);
	if((r=igb_mdic_wait(adapter,&result))<0)return r;
	return (int)(result&IGB_MDIC_DATA_MASK);
}

static int igb_mdio_write(mii_bus*bus,int addr,int reg,uint16_t value){
	igb_adapter*adapter=bus?bus->private:NULL;
	uint32_t command;
	if(!adapter||addr<0||addr>=PHY_MAX_ADDR||reg<0||reg>31)return -EINVAL;
	command=IGB_MDIC_OP_WRITE|((uint32_t)addr<<IGB_MDIC_PHY_SHIFT)|
		((uint32_t)reg<<IGB_MDIC_REG_SHIFT)|value;
	igb_write(adapter,IGB_REG_MDIC,command);
	return igb_mdic_wait(adapter,NULL);
}

static void igb_desc_sync_cpu(igb_adapter*adapter,igb_ring*ring,bool rx){
	dma_sync_single_for_cpu(adapter->dma_dev,
		rx?ring->rx_desc_dma:ring->tx_desc_dma,
		IGB_RING_SIZE*(rx?sizeof(igb_rx_desc):sizeof(igb_tx_desc)),
		DMA_BIDIRECTIONAL);
}

static void igb_desc_sync_device(igb_adapter*adapter,igb_ring*ring,bool rx){
	dma_sync_single_for_device(adapter->dma_dev,
		rx?ring->rx_desc_dma:ring->tx_desc_dma,
		IGB_RING_SIZE*(rx?sizeof(igb_rx_desc):sizeof(igb_tx_desc)),
		DMA_BIDIRECTIONAL);
}

static void igb_free_dma(igb_adapter*adapter){
	for(unsigned q=0;q<IGB_ACTIVE_QUEUE_PAIRS;q++){
		igb_ring*ring=&adapter->ring[q];
		for(unsigned i=0;i<IGB_RING_SIZE;i++){
			if(ring->tx_buffer[i].cpu)dma_free_coherent(
				adapter->dma_dev,IGB_BUFFER_SIZE,ring->tx_buffer[i].cpu,
				ring->tx_buffer[i].dma);
			if(ring->rx_buffer[i].cpu)dma_free_coherent(
				adapter->dma_dev,IGB_BUFFER_SIZE,ring->rx_buffer[i].cpu,
				ring->rx_buffer[i].dma);
			ring->tx_buffer[i]=(igb_buffer){0};
			ring->rx_buffer[i]=(igb_buffer){0};
		}
		if(ring->tx_desc)dma_free_coherent(adapter->dma_dev,
			IGB_RING_SIZE*sizeof(*ring->tx_desc),ring->tx_desc,
			ring->tx_desc_dma);
		if(ring->rx_desc)dma_free_coherent(adapter->dma_dev,
			IGB_RING_SIZE*sizeof(*ring->rx_desc),ring->rx_desc,
			ring->rx_desc_dma);
		ring->tx_desc=NULL,ring->rx_desc=NULL;
	}
}

static int igb_alloc_dma(igb_adapter*adapter){
	for(unsigned q=0;q<IGB_ACTIVE_QUEUE_PAIRS;q++){
		igb_ring*ring=&adapter->ring[q];
		ring->queue=q;
		ring->rx_desc=dma_alloc_coherent(adapter->dma_dev,
			IGB_RING_SIZE*sizeof(*ring->rx_desc),&ring->rx_desc_dma);
		ring->tx_desc=dma_alloc_coherent(adapter->dma_dev,
			IGB_RING_SIZE*sizeof(*ring->tx_desc),&ring->tx_desc_dma);
		if(!ring->rx_desc||!ring->tx_desc)goto fail;
		for(unsigned i=0;i<IGB_RING_SIZE;i++){
			ring->rx_buffer[i].cpu=dma_alloc_coherent(adapter->dma_dev,
				IGB_BUFFER_SIZE,&ring->rx_buffer[i].dma);
			ring->tx_buffer[i].cpu=dma_alloc_coherent(adapter->dma_dev,
				IGB_BUFFER_SIZE,&ring->tx_buffer[i].dma);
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
		dma_sync_single_for_device(adapter->dma_dev,ring->rx_buffer[i].dma,
			IGB_BUFFER_SIZE,DMA_FROM_DEVICE);
	}
	igb_desc_sync_device(adapter,ring,true);
	igb_desc_sync_device(adapter,ring,false);
}

static void igb_configure_ring(igb_adapter*adapter,igb_ring*ring){
	unsigned q=ring->queue;
	dma_addr_t rx=ring->rx_desc_dma,tx=ring->tx_desc_dma;
	igb_write(adapter,IGB_REG_RXDCTL(q),0);
	igb_write(adapter,IGB_REG_TXDCTL(q),0);
	igb_write(adapter,IGB_REG_RDBAL(q),(uint32_t)rx);
	igb_write(adapter,IGB_REG_RDBAH(q),(uint32_t)(rx>>32));
	igb_write(adapter,IGB_REG_RDLEN(q),IGB_RING_SIZE*sizeof(*ring->rx_desc));
	igb_write(adapter,IGB_REG_RDH(q),0);
	igb_write(adapter,IGB_REG_RDT(q),0);
	igb_write(adapter,IGB_REG_SRRCTL(q),
		IGB_SRRCTL_BSIZE_2048|IGB_SRRCTL_ADV_ONEBUF);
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

static void igb_set_filter(igb_adapter*adapter,uint32_t flags){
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
			igb_write(adapter,IGB_REG_GPIE,IGB_GPIE_MSIX_MODE|
				IGB_GPIE_PBA|IGB_GPIE_EIAME|IGB_GPIE_NSICR);
			/* RX0, TX0 and miscellaneous causes all select vector zero. */
			igb_write(adapter,IGB_REG_IVAR0,
				IGB_IVAR_VALID|(IGB_IVAR_VALID<<8));
			igb_write(adapter,IGB_REG_IVAR_MISC,IGB_IVAR_VALID<<8);
			adapter->irq_mask=BIT(0);
		}
		igb_write(adapter,IGB_REG_EITR(0),0);
		igb_write(adapter,IGB_REG_EIAC,adapter->irq_mask);
		igb_write(adapter,IGB_REG_EIAM,adapter->irq_mask);
	}else adapter->irq_mask=IGB_IRQ_CAUSES;
	igb_flush(adapter);
}

static void igb_irq_hw_enable(igb_adapter*adapter){
	if(adapter->pdev->irq_mode==PCI_IRQ_MSIX){
		igb_write(adapter,IGB_REG_EIMS,adapter->irq_mask);
		igb_write(adapter,IGB_REG_IMS,
			IGB_ICR_LSC|IGB_ICR_RXSEQ|IGB_ICR_DOUTSYNC|IGB_ICR_DRSTA);
	}else{
		igb_write(adapter,IGB_REG_IAM,adapter->irq_mask);
		igb_write(adapter,IGB_REG_IMS,adapter->irq_mask);
	}
	igb_flush(adapter);
}

static int igb_configure_hw(igb_adapter*adapter){
	uint32_t ctrl,rctl,tctl;
	CHKRET(igb_hw_reset(adapter));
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
	rctl|=IGB_RCTL_EN|IGB_RCTL_BAM|IGB_RCTL_LPE|IGB_RCTL_SECRC;
	igb_write(adapter,IGB_REG_RCTL,rctl);
	igb_set_filter(adapter,adapter->netdev->flags);
	igb_configure_interrupts(adapter);
	return 0;
}

static void igb_stop_hw(igb_adapter*adapter){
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

static void igb_tx_reclaim_locked(igb_adapter*adapter,igb_ring*ring){
	igb_desc_sync_cpu(adapter,ring,false);
	while(ring->tx_used){
		igb_tx_desc*desc=&ring->tx_desc[ring->tx_clean];
		if(!(igb_le32_to_cpu(desc->writeback.status)&IGB_TXD_STAT_DD))break;
		memzero(desc,sizeof(*desc));
		ring->tx_clean=(ring->tx_clean+1)%IGB_RING_SIZE;
		ring->tx_used--;
	}
	igb_desc_sync_device(adapter,ring,false);
}

static void igb_rx_error(igb_adapter*adapter){
	spinlock_lock(&adapter->netdev->lock);
	adapter->netdev->stats.rx_errors++;
	adapter->netdev->stats.rx_dropped++;
	spinlock_unlock(&adapter->netdev->lock);
}

static unsigned igb_clean_rx(
	igb_adapter*adapter,igb_ring*ring,unsigned generation
){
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
		valid=(status&(IGB_RXD_STAT_DD|IGB_RXD_STAT_EOP))==
			(IGB_RXD_STAT_DD|IGB_RXD_STAT_EOP)&&!(status&IGB_RXD_ERR_MASK)&&
			length>=ETH_HLEN&&length<=IGB_BUFFER_SIZE;
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);

		dma_sync_single_for_cpu(adapter->dma_dev,buffer->dma,
			IGB_BUFFER_SIZE,DMA_FROM_DEVICE);
		if(valid){
			int r=ethernet_receive(adapter->netdev,buffer->cpu,length);
			if(r&&r!=EHOSTUNREACH)igb_rx_error(adapter);
		}else igb_rx_error(adapter);
		dma_sync_single_for_device(adapter->dma_dev,buffer->dma,
			IGB_BUFFER_SIZE,DMA_FROM_DEVICE);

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

static void igb_update_link(igb_adapter*adapter){
	if(adapter->phydev){
		phy_trigger_machine(adapter->phydev);
		return;
	}
	(void)netdev_set_carrier(adapter->netdev,
		!!(igb_read(adapter,IGB_REG_STATUS)&IGB_STATUS_LU));
}

static int igb_worker(void*arg){
	igb_adapter*adapter=arg;
	for(;;){
		unsigned generation;
		uintn_t flags=spinlock_lock_irqsave(&adapter->state_lock);
		while(!adapter->stopping&&
		      (!adapter->opened||!adapter->work_pending)){
			int r=wait_queue_wait_guarded_irqsave(
				&adapter->work_wait,&adapter->state_lock,&flags);
			if(r){spinlock_unlock_irqrestore(&adapter->state_lock,flags);return r;}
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

		flags=spinlock_lock_irqsave(&adapter->state_lock);
		adapter->worker_active=false;
		wait_queue_wake_all(&adapter->work_wait);
		if(adapter->opened&&adapter->generation==generation)
			igb_irq_hw_enable(adapter);
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
	}
	return 0;
}

static bool igb_interrupt(unsigned irq,void*arg){
	igb_adapter*adapter=arg;
	uint32_t cause=0;
	uintn_t flags;
	bool handled=true;
	(void)irq;
	if(unlikely(!adapter||!adapter->io))return false;
	if(adapter->pdev->irq_mode!=PCI_IRQ_MSIX){
		cause=igb_read(adapter,IGB_REG_ICR);
		if(adapter->pdev->irq_mode==PCI_IRQ_LEGACY&&
		   !(cause&IGB_ICR_INT_ASSERTED))return false;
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
		spinlock_lock(&adapter->netdev->lock);
		adapter->netdev->stats.rx_errors++;
		adapter->netdev->stats.tx_errors++;
		spinlock_unlock(&adapter->netdev->lock);
	}
	return true;
}

static igb_adapter*igb_from_netdev(net_device*dev){
	igb_adapter**slot=dev?netdev_priv(dev):NULL;
	return slot?*slot:NULL;
}

static void igb_wait_worker_idle(igb_adapter*adapter,uintn_t*flags){
	while(adapter->worker_active)
		if(wait_queue_wait_guarded_irqsave(
			&adapter->work_wait,&adapter->state_lock,flags)!=0)break;
}

static void igb_quiesce(igb_adapter*adapter){
	uintn_t flags;
	igb_core_irq_disable(adapter);
	igb_irq_hw_disable(adapter);
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	adapter->opened=false,adapter->generation++;
	adapter->work_pending=false;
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
	if(adapter->opened){spinlock_unlock_irqrestore(&adapter->state_lock,flags);return 0;}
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
	if(unlikely(!adapter||!packet||length<ETH_HLEN||
	   length>(size_t)dev->mtu+ETH_HLEN||length>IGB_BUFFER_SIZE))RET(EINVAL);
	ring=&adapter->ring[0];
	flags=spinlock_lock_irqsave(&adapter->state_lock);
	if(!adapter->opened){spinlock_unlock_irqrestore(&adapter->state_lock,flags);RET(ENETDOWN);}
	igb_tx_reclaim_locked(adapter,ring);
	if(ring->tx_used==IGB_RING_SIZE){
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
		RET(ENOSPC);
	}
	index=ring->tx_next,desc=&ring->tx_desc[index],buffer=&ring->tx_buffer[index];
	memcpy(buffer->cpu,packet,length);
	dma_sync_single_for_device(adapter->dma_dev,buffer->dma,length,DMA_TO_DEVICE);
	memzero(desc,sizeof(*desc));
	desc->read.buffer_addr=igb_cpu_to_le64(buffer->dma);
	desc->read.cmd_type_len=igb_cpu_to_le32((uint32_t)length|
		IGB_TXD_DTYP_DATA|IGB_TXD_DCMD_EOP|IGB_TXD_DCMD_IFCS|
		IGB_TXD_DCMD_RS|IGB_TXD_DCMD_DEXT);
	desc->read.olinfo_status=igb_cpu_to_le32((uint32_t)length<<
		IGB_TXD_PAYLEN_SHIFT);
	igb_desc_sync_device(adapter,ring,false);
	ring->tx_next=(index+1)%IGB_RING_SIZE;
	ring->tx_used++;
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
	if(unlikely(!adapter||!mac||length!=ETH_ALEN||
	   !ethernet_address_valid(mac)))RET(EADDRNOTAVAIL);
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

static const net_device_ops igb_netdev_ops={
	.open=igb_open,.stop=igb_stop,.start_xmit=igb_start_xmit,
	.set_mtu=igb_set_mtu,.set_mac_address=igb_set_mac_address,
	.set_rx_mode=igb_set_rx_mode,
};

static void igb_adjust_link(net_device*dev,phy_device*phydev){
	(void)phydev;
	if(dev&&phydev)(void)netdev_set_carrier(dev,phydev->link);
}

static int igb_setup_mdio(igb_adapter*adapter){
	phy_device*candidate=NULL;
	phy_interface_t interface=PHY_INTERFACE_MODE_INTERNAL;
	mii_bus*bus;
	int r;
	if(adapter->media==IGB_MEDIA_SERDES)return 0;
	if(unlikely(!(bus=mdiobus_alloc())))return ENOMEM;
	bus->parent=adapter->dma_dev;
	bus->private=adapter;
	bus->read=igb_mdio_read;
	bus->write=igb_mdio_write;
	if(adapter->media==IGB_MEDIA_COPPER)bus->phy_mask=UINT32_MAX&~BIT(1);
	strlcpy(bus->name,"Intel igb MDIO",sizeof(bus->name));
	snprintf(bus->id,sizeof(bus->id),"%s-mdio",adapter->pdev->name);
	adapter->mdiobus=bus;
	if((r=mdiobus_register(bus))!=0)return r;
	for(unsigned addr=0;addr<PHY_MAX_ADDR;addr++)if(bus->phy_map[addr]){
		candidate=phy_device_get(bus->phy_map[addr]);
		break;
	}
	if(!candidate){
		log_warn("igb: %s did not expose a Clause 22 PHY",
			adapter->pdev->name);
		return 0;
	}
	if(adapter->media==IGB_MEDIA_SGMII)interface=PHY_INTERFACE_MODE_SGMII;
	if((r=phy_connect_direct(adapter->netdev,candidate,igb_adjust_link,
		interface))!=0){
		phy_device_put(candidate);
		log_warn("igb: %s PHY attach failed: %s",
			adapter->pdev->name,strerror(r));
		return 0;
	}
	adapter->phydev=candidate;
	return 0;
}

static void igb_release(igb_adapter*adapter){
	uintn_t flags;
	if(!adapter)return;
	if(adapter->netdev&&adapter->netdev->registered)
		(void)netdev_unregister(adapter->netdev);
	if(adapter->irq_registered){
		igb_core_irq_disable(adapter);
		igb_irq_hw_disable(adapter);
		irq_unregister_handler(adapter->irq,igb_interrupt,adapter);
		adapter->irq_registered=false;
	}
	if(adapter->worker){
		flags=spinlock_lock_irqsave(&adapter->state_lock);
		adapter->stopping=true;
		wait_queue_wake_all(&adapter->work_wait);
		spinlock_unlock_irqrestore(&adapter->state_lock,flags);
		(void)task_join(adapter->worker,NULL);
		adapter->worker=NULL;
	}
	if(adapter->phydev){
		phy_disconnect(adapter->phydev);
		phy_device_put(adapter->phydev);
		adapter->phydev=NULL;
	}
	if(adapter->mdiobus){
		if(adapter->mdiobus->registered)(void)mdiobus_unregister(adapter->mdiobus);
		mdiobus_free(adapter->mdiobus);
		adapter->mdiobus=NULL;
	}
	if(adapter->netdev){netdev_put(adapter->netdev);adapter->netdev=NULL;}
	igb_free_dma(adapter);
	if(adapter->io){
		uint32_t value=igb_read(adapter,IGB_REG_CTRL_EXT)&~IGB_CTRL_EXT_DRV_LOAD;
		igb_write(adapter,IGB_REG_CTRL_EXT,value);
		igb_irq_hw_disable(adapter);
	}
	if(adapter->pdev&&adapter->pdev->irq_mode)
		pci_free_irq_vectors(adapter->pdev);
	if(adapter->device_enabled){
		pci_clear_master(adapter->pdev);
		pci_disable_device(adapter->pdev);
		adapter->device_enabled=false;
	}
	if(adapter->pdev){
		pci_set_drvdata(adapter->pdev,NULL);
		adapter->pdev=NULL;
	}
	free(adapter);
}

static int igb_probe(pci_dev*pdev,const struct pci_device_id*id){
	igb_adapter*adapter;
	net_device*netdev;
	const igb_info*info;
	int count,r;
	if(unlikely(!pdev||!id||!id->driver_data))RET(EINVAL);
	if(unlikely(!irq_is_ready()))RET(EPROBE_DEFER);
	info=(const igb_info*)id->driver_data;
	if(unlikely(!(adapter=zalloc(sizeof(*adapter)))))RET(ENOMEM);
	adapter->pdev=pdev,adapter->info=info,adapter->irq=UINT_MAX;
	adapter->dma_dev=igb_dma_device(pdev);
	spinlock_init(&adapter->state_lock);
	adapter->work_wait=(wait_queue)wait_queue_initiator("igb-work");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	adapter->device_enabled=true;
	pci_set_master(pdev);
	if(!(pdev->resource[IGB_BAR].flags&PCI_RESOURCE_MEM)||
	   pci_resource_len(pdev,IGB_BAR)<IGB_BAR_MIN_SIZE||
	   !(adapter->io=pci_iomap(pdev,IGB_BAR))){r=ENODEV;goto fail;}
	if((r=igb_hw_reset(adapter))!=0)goto fail;
	adapter->media=igb_detect_media(adapter);
	igb_read_mac(adapter,adapter->mac);
	count=pci_alloc_irq_vectors(pdev,1,1,
		PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){r=count?:ENOSPC;goto fail;}
	adapter->irq=(unsigned)pci_irq_vector(pdev,0);
	if((r=igb_alloc_dma(adapter))!=0)goto fail;
	if((r=irq_register(adapter->irq,igb_interrupt,adapter,"igb"))!=0)goto fail;
	adapter->irq_registered=true;
	igb_core_irq_disable(adapter);
	if(unlikely(!(netdev=netdev_alloc(sizeof(igb_adapter*),"eth%d",
		&igb_netdev_ops)))){r=ENOMEM;goto fail;}
	*(igb_adapter**)netdev_priv(netdev)=adapter;
	adapter->netdev=netdev;
	netdev->parent=adapter->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=ETH_DATA_LEN;
	if((r=netdev_set_address(netdev,adapter->mac,ETH_ALEN))!=0||
	   (r=netdev_register(netdev))!=0)goto fail;
	if((r=igb_setup_mdio(adapter))!=0)goto fail;
	if(unlikely(!(adapter->worker=task_create_kernel_ex(
		"igb-rx",igb_worker,adapter,TASK_PRIORITY_DEFAULT,false
	)))){r=errno?:ENOMEM;goto fail;}
	if((r=task_start(adapter->worker))!=0){
		task_free(adapter->worker),adapter->worker=NULL;
		goto fail;
	}
	pci_set_drvdata(pdev,adapter);
	if((r=netdev_set_up(netdev,true))!=0)goto fail;
	log_info("igb: %s %s, %s, %u/%u queue pair, IRQ %u (%s), "
		"MAC %02x:%02x:%02x:%02x:%02x:%02x",
		pdev->name,info->name,
		adapter->media==IGB_MEDIA_COPPER?"copper":
		adapter->media==IGB_MEDIA_SGMII?"SGMII":"SerDes",
		IGB_ACTIVE_QUEUE_PAIRS,info->max_queues,adapter->irq,
		pdev->irq_mode==PCI_IRQ_MSIX?"MSI-X":
		pdev->irq_mode==PCI_IRQ_MSI?"MSI":"INTx",
		adapter->mac[0],adapter->mac[1],adapter->mac[2],
		adapter->mac[3],adapter->mac[4],adapter->mac[5]);
	return 0;
fail:
	igb_release(adapter);
	return r;
}

static void igb_remove(pci_dev*pdev){igb_release(pci_get_drvdata(pdev));}

static const igb_info igb_82575_copper={"82575",IGB_MAC_82575,IGB_MEDIA_COPPER,4};
static const igb_info igb_82575_serdes={"82575",IGB_MAC_82575,IGB_MEDIA_SERDES,4};
static const igb_info igb_82576_copper={"82576",IGB_MAC_82576,IGB_MEDIA_COPPER,16};
static const igb_info igb_82576_serdes={"82576",IGB_MAC_82576,IGB_MEDIA_SERDES,16};
static const igb_info igb_82580_copper={"82580",IGB_MAC_82580,IGB_MEDIA_COPPER,8};
static const igb_info igb_82580_sgmii={"82580",IGB_MAC_82580,IGB_MEDIA_SGMII,8};
static const igb_info igb_82580_serdes={"82580",IGB_MAC_82580,IGB_MEDIA_SERDES,8};
static const igb_info igb_i350_copper={"I350",IGB_MAC_I350,IGB_MEDIA_COPPER,8};
static const igb_info igb_i350_sgmii={"I350",IGB_MAC_I350,IGB_MEDIA_SGMII,8};
static const igb_info igb_i350_serdes={"I350",IGB_MAC_I350,IGB_MEDIA_SERDES,8};
static const igb_info igb_i354_sgmii={"I354",IGB_MAC_I354,IGB_MEDIA_SGMII,8};
static const igb_info igb_i354_serdes={"I354",IGB_MAC_I354,IGB_MEDIA_SERDES,8};
static const igb_info igb_i210_copper={"I210",IGB_MAC_I210,IGB_MEDIA_COPPER,4};
static const igb_info igb_i210_sgmii={"I210",IGB_MAC_I210,IGB_MEDIA_SGMII,4};
static const igb_info igb_i210_serdes={"I210",IGB_MAC_I210,IGB_MEDIA_SERDES,4};
static const igb_info igb_i211_copper={"I211",IGB_MAC_I211,IGB_MEDIA_COPPER,2};

#define IGB_PCI_ID(_device,_info) { \
	.vendor=IGB_VENDOR_ID,.device=(_device), \
	.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID, \
	.driver_data=(uintptr_t)&(_info), \
}

static const struct pci_device_id igb_pci_ids[]={
	IGB_PCI_ID(0x1f40,igb_i354_serdes),
	IGB_PCI_ID(0x1f41,igb_i354_sgmii),
	IGB_PCI_ID(0x1f45,igb_i354_serdes),
	IGB_PCI_ID(0x1539,igb_i211_copper),
	IGB_PCI_ID(0x1533,igb_i210_copper),
	IGB_PCI_ID(0x1536,igb_i210_serdes),
	IGB_PCI_ID(0x1537,igb_i210_serdes),
	IGB_PCI_ID(0x1538,igb_i210_sgmii),
	IGB_PCI_ID(0x157b,igb_i210_copper),
	IGB_PCI_ID(0x157c,igb_i210_serdes),
	IGB_PCI_ID(0x1521,igb_i350_copper),
	IGB_PCI_ID(0x1522,igb_i350_serdes),
	IGB_PCI_ID(0x1523,igb_i350_serdes),
	IGB_PCI_ID(0x1524,igb_i350_sgmii),
	IGB_PCI_ID(0x150e,igb_82580_copper),
	IGB_PCI_ID(0x150f,igb_82580_serdes),
	IGB_PCI_ID(0x1527,igb_82580_serdes),
	IGB_PCI_ID(0x1510,igb_82580_serdes),
	IGB_PCI_ID(0x1511,igb_82580_sgmii),
	IGB_PCI_ID(0x1516,igb_82580_copper),
	IGB_PCI_ID(0x0438,igb_82580_sgmii),
	IGB_PCI_ID(0x043a,igb_82580_serdes),
	IGB_PCI_ID(0x043c,igb_82580_serdes),
	IGB_PCI_ID(0x0440,igb_82580_serdes),
	IGB_PCI_ID(0x10c9,igb_82576_copper),
	IGB_PCI_ID(0x150a,igb_82576_copper),
	IGB_PCI_ID(0x1518,igb_82576_serdes),
	IGB_PCI_ID(0x10e6,igb_82576_serdes),
	IGB_PCI_ID(0x10e7,igb_82576_serdes),
	IGB_PCI_ID(0x150d,igb_82576_serdes),
	IGB_PCI_ID(0x1526,igb_82576_copper),
	IGB_PCI_ID(0x10e8,igb_82576_copper),
	IGB_PCI_ID(0x10a7,igb_82575_copper),
	IGB_PCI_ID(0x10a9,igb_82575_serdes),
	IGB_PCI_ID(0x10d6,igb_82575_copper),
	{},
};

static pci_driver igb_driver={
	.name="igb",
	.id_table=igb_pci_ids,
	.probe=igb_probe,
	.remove=igb_remove,
};

REGISTER_PCI_DRIVER(igb_driver);
