/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synopsys DesignWare Ethernet common descriptor-ring and netdevice core. */

#define TAG "stmmac"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/irq.h>
#include<kernel/log.h>
#include<kernel/dma.h>
#include<kernel/ethernet.h>
#include<kernel/pinctrl.h>
#include<kernel/timer.h>
#include<platform.h>
#include"stmmac.h"

/* Legacy normal descriptors, as defined by the DWMAC 3.x databooks. */
#define RDES0_OWN             BIT(31)
#define RDES0_FRAME_LEN_MASK  (0x3fffU<<16)
#define RDES0_LAST            BIT(8)
#define RDES0_FIRST           BIT(9)
#define RDES0_ERROR           BIT(15)
#define RDES1_SIZE_MASK       0x7ffU
#define RDES1_END_RING        BIT(25)
#define TDES0_OWN             BIT(31)
#define TDES0_ERROR           BIT(15)
#define TDES1_SIZE_MASK       0x7ffU
#define TDES1_END_RING        BIT(25)
#define TDES1_FIRST           BIT(29)
#define TDES1_LAST            BIT(30)
#define TDES1_INTERRUPT       BIT(31)

/* DWMAC4 read/write-back descriptors. */
#define D4_RDES3_LEN_MASK      0x7fffU
#define D4_RDES3_ERROR         BIT(15)
#define D4_RDES3_BUF1_VALID    BIT(24)
#define D4_RDES3_LAST          BIT(28)
#define D4_RDES3_IOC           BIT(30)
#define D4_RDES3_OWN           BIT(31)
#define D4_TDES2_SIZE_MASK     0x3fffU
#define D4_TDES2_IOC           BIT(31)
#define D4_TDES3_ERROR         BIT(15)
#define D4_TDES3_FIRST         BIT(29)
#define D4_TDES3_LAST          BIT(28)
#define D4_TDES3_OWN           BIT(31)

static uint32_t stmmac_low32(dma_addr_t address){return (uint32_t)address;}
static uint32_t stmmac_high32(dma_addr_t address){return (uint32_t)(address>>32);}

static bool stmmac_dma_address_ok(stmmac_priv*priv,dma_addr_t address){
	return priv->hw->dma_64bit||stmmac_high32(address)==0;
}

static void stmmac_make_mac(stmmac_priv*priv,uint8_t mac[ETH_ALEN]){
	uint64_t value=priv->dev->res?priv->dev->res->real:(uintptr_t)priv;
	mac[0]=0x02;
	mac[1]=(uint8_t)(value>>32);
	mac[2]=(uint8_t)(value>>24);
	mac[3]=(uint8_t)(value>>16);
	mac[4]=(uint8_t)(value>>8);
	mac[5]=(uint8_t)value;
}

static void stmmac_read_mac(stmmac_priv*priv,uint8_t mac[ETH_ALEN]){
	fdt tree=of_node_get_fdt(&priv->dev->of);
	const uint8_t*property=NULL;
	int length=0;
	if(tree)property=fdt_getprop(tree,priv->dev->of.node,"local-mac-address",&length);
	if((!property||length!=ETH_ALEN)&&tree)
		property=fdt_getprop(tree,priv->dev->of.node,"mac-address",&length);
	if(property&&length==ETH_ALEN&&ethernet_address_valid(property))
		memcpy(mac,property,ETH_ALEN);
	else stmmac_make_mac(priv,mac);
}

static void stmmac_desc_sync_cpu(stmmac_priv*priv,bool rx){
	dma_sync_single_for_cpu(priv->dev,rx?priv->rx_desc_dma:priv->tx_desc_dma,
		(rx?STMMAC_RX_RING_SIZE:STMMAC_TX_RING_SIZE)*sizeof(stmmac_desc),
		DMA_BIDIRECTIONAL);
}

static void stmmac_desc_sync_device(stmmac_priv*priv,bool rx){
	dma_sync_single_for_device(priv->dev,rx?priv->rx_desc_dma:priv->tx_desc_dma,
		(rx?STMMAC_RX_RING_SIZE:STMMAC_TX_RING_SIZE)*sizeof(stmmac_desc),
		DMA_BIDIRECTIONAL);
}

static void stmmac_init_rx_desc(stmmac_priv*priv,unsigned index){
	stmmac_desc*desc=&priv->rx_desc[index];
	memzero(desc,sizeof(*desc));
	if(priv->hw->descriptor_v4){
		desc->des0=stmmac_low32(priv->rx_buf[index].dma);
		desc->des1=stmmac_high32(priv->rx_buf[index].dma);
		desc->des3=D4_RDES3_OWN|D4_RDES3_BUF1_VALID|D4_RDES3_IOC;
	}else{
		desc->des1=((STMMAC_BUFFER_SIZE-1)&RDES1_SIZE_MASK)|
			(index==STMMAC_RX_RING_SIZE-1?RDES1_END_RING:0);
		desc->des2=stmmac_low32(priv->rx_buf[index].dma);
		desc->des0=RDES0_OWN;
	}
}

static void stmmac_init_tx_desc(stmmac_priv*priv,unsigned index){
	stmmac_desc*desc=&priv->tx_desc[index];
	memzero(desc,sizeof(*desc));
	if(priv->hw->descriptor_v4){
		desc->des0=stmmac_low32(priv->tx_buf[index].dma);
		desc->des1=stmmac_high32(priv->tx_buf[index].dma);
	}else{
		desc->des1=index==STMMAC_TX_RING_SIZE-1?TDES1_END_RING:0;
		desc->des2=stmmac_low32(priv->tx_buf[index].dma);
	}
}

static bool stmmac_rx_owned(stmmac_priv*priv,stmmac_desc*desc){
	return !!((priv->hw->descriptor_v4?desc->des3:desc->des0)&BIT(31));
}

static bool stmmac_tx_owned(stmmac_priv*priv,stmmac_desc*desc){
	return !!((priv->hw->descriptor_v4?desc->des3:desc->des0)&BIT(31));
}

static size_t stmmac_rx_length(stmmac_priv*priv,stmmac_desc*desc,bool*valid){
	uint32_t status=priv->hw->descriptor_v4?desc->des3:desc->des0;
	if(priv->hw->descriptor_v4){
		*valid=!!(status&D4_RDES3_LAST)&&!(status&D4_RDES3_ERROR);
		return status&D4_RDES3_LEN_MASK;
	}
	*valid=(status&(RDES0_FIRST|RDES0_LAST))==(RDES0_FIRST|RDES0_LAST)&&
		!(status&RDES0_ERROR);
	return (status&RDES0_FRAME_LEN_MASK)>>16;
}

static void stmmac_tx_reclaim_locked(stmmac_priv*priv){
	stmmac_desc_sync_cpu(priv,false);
	while(priv->tx_used){
		stmmac_desc*desc=&priv->tx_desc[priv->tx_tail];
		if(stmmac_tx_owned(priv,desc))break;
		if((priv->hw->descriptor_v4?desc->des3:desc->des0)&
			(priv->hw->descriptor_v4?D4_TDES3_ERROR:TDES0_ERROR)){
			spinlock_lock(&priv->netdev->lock);
			priv->netdev->stats.tx_errors++;
			spinlock_unlock(&priv->netdev->lock);
		}
		stmmac_init_tx_desc(priv,priv->tx_tail);
		priv->tx_tail=(priv->tx_tail+1)%STMMAC_TX_RING_SIZE;
		priv->tx_used--;
	}
	stmmac_desc_sync_device(priv,false);
}

static bool stmmac_rx_ready(stmmac_priv*priv){
	bool ready;
	stmmac_desc_sync_cpu(priv,true);
	ready=!stmmac_rx_owned(priv,&priv->rx_desc[priv->rx_cur]);
	return ready;
}

static int stmmac_rx_worker(void*arg){
	stmmac_priv*priv=arg;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&priv->state_lock);
		while(!priv->stopping&&(!priv->opened||
		      (!priv->rx_pending&&!stmmac_rx_ready(priv)))){
			int r=wait_queue_wait_guarded_irqsave(
				&priv->rx_wait,&priv->state_lock,&flags
			);
			if(r){spinlock_unlock_irqrestore(&priv->state_lock,flags);return r;}
		}
		if(priv->stopping){spinlock_unlock_irqrestore(&priv->state_lock,flags);break;}
		priv->rx_pending=false;
		spinlock_unlock_irqrestore(&priv->state_lock,flags);

		for(;;){
			stmmac_desc*desc;
			stmmac_buffer*buffer;
			size_t length;
			bool valid;
			unsigned index;
			flags=spinlock_lock_irqsave(&priv->state_lock);
			if(!priv->opened){
				spinlock_unlock_irqrestore(&priv->state_lock,flags);
				break;
			}
			stmmac_desc_sync_cpu(priv,true);
			index=priv->rx_cur,desc=&priv->rx_desc[index];
			if(stmmac_rx_owned(priv,desc)){
				spinlock_unlock_irqrestore(&priv->state_lock,flags);
				break;
			}
			buffer=&priv->rx_buf[index];
			length=stmmac_rx_length(priv,desc,&valid);
			spinlock_unlock_irqrestore(&priv->state_lock,flags);

			dma_sync_single_for_cpu(priv->dev,buffer->dma,STMMAC_BUFFER_SIZE,
				DMA_FROM_DEVICE);
			/* DWMAC reports the trailing Ethernet FCS in the frame length. */
			if(length>=4)length-=4;
			if(valid&&length>=ETH_HLEN&&length<=STMMAC_BUFFER_SIZE){
				int r=ethernet_receive(priv->netdev,buffer->cpu,length);
				if(r&&r!=EHOSTUNREACH){
					spinlock_lock(&priv->netdev->lock);
					priv->netdev->stats.rx_errors++;
					spinlock_unlock(&priv->netdev->lock);
				}
			}else{
				spinlock_lock(&priv->netdev->lock);
				priv->netdev->stats.rx_errors++;
				priv->netdev->stats.rx_dropped++;
				spinlock_unlock(&priv->netdev->lock);
			}

			dma_sync_single_for_device(priv->dev,buffer->dma,STMMAC_BUFFER_SIZE,
				DMA_FROM_DEVICE);
			flags=spinlock_lock_irqsave(&priv->state_lock);
			stmmac_init_rx_desc(priv,index);
			priv->rx_cur=(index+1)%STMMAC_RX_RING_SIZE;
			stmmac_desc_sync_device(priv,true);
			if(priv->hw->kick_rx)priv->hw->kick_rx(priv,
				priv->rx_desc_dma+index*sizeof(stmmac_desc));
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
		}
	}
	return 0;
}

static bool stmmac_irq(unsigned irq,void*arg){
	stmmac_priv*priv=arg;
	uint32_t status;
	uintn_t flags;
	(void)irq;
	if(unlikely(!priv||!priv->hw||!priv->opened))return false;
	status=priv->hw->irq_status(priv);
	if(!status)return false;
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(status&STMMAC_IRQ_TX)stmmac_tx_reclaim_locked(priv);
	if(status&STMMAC_IRQ_RX){
		priv->rx_pending=true;
		wait_queue_wake_all(&priv->rx_wait);
	}
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	if(status&STMMAC_IRQ_FATAL){
		spinlock_lock(&priv->netdev->lock);
		priv->netdev->stats.rx_errors++;
		priv->netdev->stats.tx_errors++;
		spinlock_unlock(&priv->netdev->lock);
	}
	return true;
}

static stmmac_priv*stmmac_from_netdev(net_device*dev){
	stmmac_priv**slot=dev?netdev_priv(dev):NULL;
	return slot?*slot:NULL;
}

static void stmmac_adjust_link(net_device*dev,phy_device*phydev){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	if(!priv||!phydev)return;
	if(phydev->link&&priv->hw->set_link)
		priv->hw->set_link(priv,phydev->speed,phydev->duplex);
	(void)netdev_set_carrier(dev,phydev->link);
}

static int stmmac_open(net_device*dev){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	uintn_t flags;
	int r;
	if(unlikely(!priv))RET(ENODEV);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(priv->opened){spinlock_unlock_irqrestore(&priv->state_lock,flags);return 0;}
	priv->rx_cur=priv->tx_head=priv->tx_tail=priv->tx_used=0;
	for(unsigned i=0;i<STMMAC_RX_RING_SIZE;i++)stmmac_init_rx_desc(priv,i);
	for(unsigned i=0;i<STMMAC_TX_RING_SIZE;i++)stmmac_init_tx_desc(priv,i);
	stmmac_desc_sync_device(priv,true);
	stmmac_desc_sync_device(priv,false);
	priv->opened=true;
	priv->rx_pending=true;
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	if((r=priv->hw->init(priv))!=0)goto fail;
	priv->hw->set_mac(priv,dev->dev_addr);
	priv->hw->set_filter(priv,dev->flags);
	priv->hw->start(priv);
	irq_enable(priv->irq);
	if(priv->phydev){
		if((r=phy_start(priv->phydev))!=0)goto fail_started;
	}else (void)netdev_set_carrier(dev,true);
	wait_queue_wake_all(&priv->rx_wait);
	return 0;
fail_started:
	irq_disable(priv->irq);
	priv->hw->stop(priv);
fail:
	flags=spinlock_lock_irqsave(&priv->state_lock);
	priv->opened=false;
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	return r;
}

static int stmmac_stop(net_device*dev){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!priv))RET(ENODEV);
	if(priv->phydev)(void)phy_stop(priv->phydev);
	irq_disable(priv->irq);
	priv->hw->stop(priv);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	priv->opened=false;
	stmmac_tx_reclaim_locked(priv);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	(void)netdev_set_carrier(dev,false);
	return 0;
}

static int stmmac_xmit(net_device*dev,const void*packet,size_t length){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	stmmac_desc*desc;
	stmmac_buffer*buffer;
	uintn_t flags;
	unsigned index;
	if(unlikely(!priv||!packet||length<ETH_HLEN||length>STMMAC_BUFFER_SIZE))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(!priv->opened){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		RET(ENETDOWN);
	}
	stmmac_tx_reclaim_locked(priv);
	if(priv->tx_used==STMMAC_TX_RING_SIZE){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		RET(ENOSPC);
	}
	index=priv->tx_head,desc=&priv->tx_desc[index],buffer=&priv->tx_buf[index];
	memcpy(buffer->cpu,packet,length);
	dma_sync_single_for_device(priv->dev,buffer->dma,length,DMA_TO_DEVICE);
	if(priv->hw->descriptor_v4){
		desc->des0=stmmac_low32(buffer->dma);
		desc->des1=stmmac_high32(buffer->dma);
		desc->des2=((uint32_t)length&D4_TDES2_SIZE_MASK)|D4_TDES2_IOC;
		desc->des3=((uint32_t)length&0x7fffU)|D4_TDES3_FIRST|
			D4_TDES3_LAST|D4_TDES3_OWN;
	}else{
		desc->des0=TDES0_OWN;
		desc->des1=((uint32_t)length&TDES1_SIZE_MASK)|TDES1_FIRST|
			TDES1_LAST|TDES1_INTERRUPT|
			(index==STMMAC_TX_RING_SIZE-1?TDES1_END_RING:0);
		desc->des2=stmmac_low32(buffer->dma);
	}
	stmmac_desc_sync_device(priv,false);
	priv->tx_head=(index+1)%STMMAC_TX_RING_SIZE;
	priv->tx_used++;
	priv->hw->kick_tx(priv,
		priv->tx_desc_dma+priv->tx_head*sizeof(stmmac_desc));
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	return 0;
}

static int stmmac_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=ETH_MIN_MTU&&mtu<=ETH_DATA_LEN?0:EINVAL;
}

static int stmmac_set_mac(net_device*dev,const void*address,size_t length){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	if(unlikely(!priv||!address||length!=ETH_ALEN||
		!ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	priv->hw->set_mac(priv,address);
	return 0;
}

static int stmmac_set_rx_mode(net_device*dev,uint32_t flags){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	if(unlikely(!priv))RET(ENODEV);
	priv->hw->set_filter(priv,flags);
	return 0;
}

static const net_device_ops stmmac_netdev_ops={
	.open=stmmac_open,.stop=stmmac_stop,.start_xmit=stmmac_xmit,
	.set_mtu=stmmac_set_mtu,.set_mac_address=stmmac_set_mac,
	.set_rx_mode=stmmac_set_rx_mode,
};

static int stmmac_mdio_read(mii_bus*bus,int addr,int reg){
	stmmac_priv*priv=bus?bus->private:NULL;
	return priv&&priv->hw->mdio_read?priv->hw->mdio_read(priv,addr,reg):-ENODEV;
}

static int stmmac_mdio_write(mii_bus*bus,int addr,int reg,uint16_t value){
	stmmac_priv*priv=bus?bus->private:NULL;
	return priv&&priv->hw->mdio_write?
		priv->hw->mdio_write(priv,addr,reg,value):-ENODEV;
}

static void stmmac_find_mdio_node(device*dev,of_node*out){
	fdt tree=of_node_get_fdt(&dev->of);
	uint32_t phandle;
	int child;
	*out=dev->of;
	if(!tree)return;
	if(of_read_u32(&dev->of,"phy-handle",&phandle)==0){
		of_node phy;
		int parent;
		if(of_find_node_by_phandle(&dev->of,phandle,&phy)==0&&
		   (parent=fdt_parent_offset(tree,phy.node))>=0){
			*out=(of_node){.fdt=phy.fdt,.node=parent};
			return;
		}
	}
	fdt_for_each_subnode(child,tree,dev->of.node){
		of_node node={.fdt=dev->of.fdt,.node=child};
		if(of_is_compatible(&node,"snps,dwmac-mdio")){
			*out=node;
			return;
		}
	}
}

static int stmmac_alloc_dma(stmmac_priv*priv){
	size_t rx_bytes=STMMAC_RX_RING_SIZE*sizeof(stmmac_desc);
	size_t tx_bytes=STMMAC_TX_RING_SIZE*sizeof(stmmac_desc);
	priv->rx_desc=dma_alloc_coherent(priv->dev,rx_bytes,&priv->rx_desc_dma);
	priv->tx_desc=dma_alloc_coherent(priv->dev,tx_bytes,&priv->tx_desc_dma);
	if(!priv->rx_desc||!priv->tx_desc)goto fail;
	if(!stmmac_dma_address_ok(priv,priv->rx_desc_dma)||
	   !stmmac_dma_address_ok(priv,priv->tx_desc_dma))goto fail;
	for(unsigned i=0;i<STMMAC_RX_RING_SIZE;i++){
		priv->rx_buf[i].cpu=dma_alloc_coherent(
			priv->dev,STMMAC_BUFFER_SIZE,&priv->rx_buf[i].dma
		);
		if(!priv->rx_buf[i].cpu||!stmmac_dma_address_ok(priv,priv->rx_buf[i].dma))
			goto fail;
	}
	for(unsigned i=0;i<STMMAC_TX_RING_SIZE;i++){
		priv->tx_buf[i].cpu=dma_alloc_coherent(
			priv->dev,STMMAC_BUFFER_SIZE,&priv->tx_buf[i].dma
		);
		if(!priv->tx_buf[i].cpu||!stmmac_dma_address_ok(priv,priv->tx_buf[i].dma))
			goto fail;
	}
	return 0;
fail:
	return ENOMEM;
}

static void stmmac_free_dma(stmmac_priv*priv){
	for(unsigned i=0;i<STMMAC_TX_RING_SIZE;i++)if(priv->tx_buf[i].cpu){
		dma_free_coherent(priv->dev,STMMAC_BUFFER_SIZE,
			priv->tx_buf[i].cpu,priv->tx_buf[i].dma);
		priv->tx_buf[i].cpu=NULL;
	}
	for(unsigned i=0;i<STMMAC_RX_RING_SIZE;i++)if(priv->rx_buf[i].cpu){
		dma_free_coherent(priv->dev,STMMAC_BUFFER_SIZE,
			priv->rx_buf[i].cpu,priv->rx_buf[i].dma);
		priv->rx_buf[i].cpu=NULL;
	}
	if(priv->tx_desc){
		dma_free_coherent(priv->dev,STMMAC_TX_RING_SIZE*sizeof(stmmac_desc),
			priv->tx_desc,priv->tx_desc_dma);
		priv->tx_desc=NULL;
	}
	if(priv->rx_desc){
		dma_free_coherent(priv->dev,STMMAC_RX_RING_SIZE*sizeof(stmmac_desc),
			priv->rx_desc,priv->rx_desc_dma);
		priv->rx_desc=NULL;
	}
}

int stmmac_probe(device*dev,const stmmac_platform_data*plat){
	stmmac_priv*priv;
	net_device*netdev=NULL;
	of_node mdio_node;
	uint8_t mac[ETH_ALEN];
	unsigned irq;
	irq_type irq_type;
	int r;
	if(unlikely(!dev||!dev->data||!dev->res||dev->res->length<0x1000||
		!plat||!plat->ops))RET(EINVAL);
	priv=dev->data;
	priv->dev=dev,priv->base=(uint8_t*)(uintptr_t)dev->res->base;
	priv->plat=plat,priv->hw=plat->ops,priv->glue=plat->private;
	spinlock_init(&priv->state_lock);
	priv->rx_wait=(wait_queue)wait_queue_initiator("stmmac-rx");
	if((r=of_irq_get(&dev->of,0,&irq,&irq_type))!=0)return r;
	priv->irq=irq,priv->irq_type=irq_type;
	priv->clock=clk_get_optional(dev,"stmmaceth");
	if(!priv->clock&&errno)return errno;
	if(!priv->clock){
		priv->clock=clk_get_optional(dev,NULL);
		if(!priv->clock&&errno)return errno;
	}
	if(priv->clock&&(r=clk_prepare_enable(priv->clock))!=0)goto fail_clock;
	priv->reset=reset_control_get_optional(dev,"stmmaceth");
	if(!priv->reset&&errno){r=errno;goto fail_enabled;}
	if(priv->reset&&(r=reset_control_reset(priv->reset))!=0)goto fail_reset;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail_reset;
	if(plat->setup&&(r=plat->setup(priv))!=0)goto fail_reset;
	if((r=priv->hw->reset(priv))!=0){if(r<0)r=-r;goto fail_setup;}
	if((r=stmmac_alloc_dma(priv))!=0)goto fail_setup;
	if((r=irq_register(irq,stmmac_irq,priv,"stmmac"))!=0)goto fail_dma;
	priv->irq_claimed=true;
	if((r=irq_set_type(irq,irq_type))!=0)goto fail_irq;
	if(unlikely(!(priv->mdiobus=mdiobus_alloc()))){r=ENOMEM;goto fail_irq;}
	priv->mdiobus->parent=dev;
	priv->mdiobus->private=priv;
	priv->mdiobus->read=stmmac_mdio_read;
	priv->mdiobus->write=stmmac_mdio_write;
	strlcpy(priv->mdiobus->name,"stmmac MDIO",sizeof(priv->mdiobus->name));
	snprintf(priv->mdiobus->id,sizeof(priv->mdiobus->id),"%s-mdio",dev->id);
	stmmac_find_mdio_node(dev,&mdio_node);
	priv->mdiobus->of_node=mdio_node;
	if((r=mdiobus_register(priv->mdiobus))!=0)goto fail_bus;
	if(unlikely(!(netdev=netdev_alloc(sizeof(stmmac_priv*),"eth%d",
		&stmmac_netdev_ops)))){r=ENOMEM;goto fail_mdio;}
	*(stmmac_priv**)netdev_priv(netdev)=priv;
	priv->netdev=netdev,netdev->parent=dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=ETH_DATA_LEN;
	stmmac_read_mac(priv,mac);
	if((r=netdev_set_address(netdev,mac,ETH_ALEN))!=0||
	   (r=netdev_register(netdev))!=0)goto fail_netdev;
	priv->phydev=of_phy_connect(dev,netdev,priv->mdiobus,stmmac_adjust_link);
	if(unlikely(!(priv->rx_worker=task_create_kernel_ex(
		"stmmac-rx",stmmac_rx_worker,priv,TASK_PRIORITY_DEFAULT,false
	)))){r=errno?:ENOMEM;goto fail_registered;}
	if((r=task_start(priv->rx_worker))!=0){
		task_free(priv->rx_worker),priv->rx_worker=NULL;
		goto fail_registered;
	}
	if((r=netdev_set_up(netdev,true))!=0)goto fail_worker;
	dev_info(dev,"%s %s at 0x%"FMT_H64" irq %u, MAC %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,priv->hw->name,dev->res->real,irq,
		mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
	return 0;
fail_worker:
	spinlock_lock(&priv->state_lock);
	priv->stopping=true;
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock(&priv->state_lock);
	(void)task_join(priv->rx_worker,NULL);
	priv->rx_worker=NULL;
fail_registered:
	if(netdev->registered)(void)netdev_unregister(netdev);
fail_netdev:
	if(priv->phydev){
		phy_disconnect(priv->phydev);
		phy_device_put(priv->phydev);
		priv->phydev=NULL;
	}
	netdev_put(netdev);
	priv->netdev=NULL;
fail_mdio:
	(void)mdiobus_unregister(priv->mdiobus);
fail_bus:
	mdiobus_free(priv->mdiobus),priv->mdiobus=NULL;
fail_irq:
	irq_unregister_handler(irq,stmmac_irq,priv);
	priv->irq_claimed=false;
fail_dma:
	stmmac_free_dma(priv);
fail_setup:
	if(plat->cleanup)plat->cleanup(priv);
fail_reset:
	reset_control_put(priv->reset),priv->reset=NULL;
fail_enabled:
	if(priv->clock)clk_disable_unprepare(priv->clock);
fail_clock:
	clk_put(priv->clock),priv->clock=NULL;
	return r;
}
