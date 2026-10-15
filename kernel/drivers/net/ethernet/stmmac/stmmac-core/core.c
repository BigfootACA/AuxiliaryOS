/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synopsys DesignWare Ethernet common descriptor-ring and netdevice core. */

#define TAG "stmmac"
#include"stmmac-core.h"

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

static uint32_t stmmac_low32(dma_addr_t address){
	return (uint32_t)address;
}

static uint32_t stmmac_high32(dma_addr_t address){
	return (uint32_t)(address>>32);
}


static void stmmac_make_mac(stmmac_priv*priv,uint8_t mac[ETH_ALEN]){
	uint64_t value = priv->physical ? priv->physical : (uintptr_t)priv;
	mac[0]=0x02;
	mac[1]=(uint8_t)(value>>32);
	mac[2]=(uint8_t)(value>>24);
	mac[3]=(uint8_t)(value>>16);
	mac[4]=(uint8_t)(value>>8);
	mac[5]=(uint8_t)value;
}

void stmmac_read_mac(stmmac_priv*priv,uint8_t mac[ETH_ALEN]){
	fdt tree = of_node_get_fdt(&priv->firmware);
	const uint8_t*property=NULL;
	int length=0;
	if (tree)
		property = fdt_getprop(tree, priv->firmware.node,
				       "local-mac-address", &length);
	if((!property||length!=ETH_ALEN)&&tree)
		property = fdt_getprop(tree, priv->firmware.node, "mac-address",
				       &length);
	if (priv->mac_supplied)
		memcpy(mac, priv->initial_mac, ETH_ALEN);
	else if (property && length == ETH_ALEN &&
		 ethernet_address_valid(property))
		memcpy(mac,property,ETH_ALEN);
	else stmmac_make_mac(priv,mac);
}

static void stmmac_desc_sync_cpu(stmmac_priv*priv,bool rx){
	dma_addr_t address=rx?priv->rx_desc_dma:priv->tx_desc_dma;
	size_t length=(rx?STMMAC_RX_RING_SIZE:STMMAC_TX_RING_SIZE)*sizeof(stmmac_desc);
	dma_sync_single_for_cpu(priv->dma_dev, address, length,
				DMA_BIDIRECTIONAL);
}

static void stmmac_desc_sync_device(stmmac_priv*priv,bool rx){
	dma_addr_t address=rx?priv->rx_desc_dma:priv->tx_desc_dma;
	size_t length=(rx?STMMAC_RX_RING_SIZE:STMMAC_TX_RING_SIZE)*sizeof(stmmac_desc);
	dma_sync_single_for_device(priv->dma_dev, address, length,
				   DMA_BIDIRECTIONAL);
}

static void stmmac_init_rx_desc(stmmac_priv*priv,unsigned index){
	stmmac_desc*desc=&priv->rx_desc[index];
	memzero(desc,sizeof(*desc));
	if(priv->hw->descriptor_v4){
		desc->des0 = stmmac_low32(priv->rx_buf[index].hw);
		desc->des1 = stmmac_high32(priv->rx_buf[index].hw);
		__atomic_thread_fence(__ATOMIC_RELEASE);
		desc->des3=D4_RDES3_OWN|D4_RDES3_BUF1_VALID|D4_RDES3_IOC;
	}else{
		desc->des1=((STMMAC_BUFFER_SIZE-1)&RDES1_SIZE_MASK)|
			(index==STMMAC_RX_RING_SIZE-1?RDES1_END_RING:0);
		desc->des2 = stmmac_low32(priv->rx_buf[index].hw);
		__atomic_thread_fence(__ATOMIC_RELEASE);
		desc->des0=RDES0_OWN;
	}
}

static void stmmac_init_tx_desc(stmmac_priv*priv,unsigned index){
	stmmac_desc*desc=&priv->tx_desc[index];
	memzero(desc,sizeof(*desc));
	if(priv->hw->descriptor_v4){
		desc->des0 = stmmac_low32(priv->tx_buf[index].hw);
		desc->des1 = stmmac_high32(priv->tx_buf[index].hw);
	}else{
		desc->des1=index==STMMAC_TX_RING_SIZE-1?TDES1_END_RING:0;
		desc->des2 = stmmac_low32(priv->tx_buf[index].hw);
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
	bool freed=false;
	uintn_t flags;
	stmmac_desc_sync_cpu(priv,false);
	while(priv->tx_used){
		stmmac_desc*desc=&priv->tx_desc[priv->tx_tail];
		if(stmmac_tx_owned(priv,desc))break;
		if((priv->hw->descriptor_v4?desc->des3:desc->des0)&(priv->hw->descriptor_v4?D4_TDES3_ERROR:TDES0_ERROR)){
			flags=spinlock_lock_irqsave(&priv->netdev->lock);
			priv->netdev->stats.tx_errors++;
			spinlock_unlock_irqrestore(&priv->netdev->lock,flags);
		}
		stmmac_init_tx_desc(priv,priv->tx_tail);
		priv->tx_tail=(priv->tx_tail+1)%STMMAC_TX_RING_SIZE;
		priv->tx_used--;
		freed=true;
	}
	stmmac_desc_sync_device(priv,false);
	if(freed)(void)netdev_tx_wake(priv->netdev);
}

static bool stmmac_rx_ready(stmmac_priv*priv){
	bool ready;
	stmmac_desc_sync_cpu(priv,true);
	ready=!stmmac_rx_owned(priv,&priv->rx_desc[priv->rx_cur]);
	return ready;
}

void stmmac_wait_rx_idle(stmmac_priv*priv){
	uintn_t flags=spinlock_lock_irqsave(&priv->state_lock);
	while(priv->rx_active){
		int r=wait_queue_wait_guarded_irqsave(
			&priv->rx_wait,&priv->state_lock,&flags
		);
		if(r){
			/* Device shutdown is irreversible once DMA has been stopped. */
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
			task_msleep(1);
			flags=spinlock_lock_irqsave(&priv->state_lock);
		}
	}
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
}

int stmmac_rx_worker(void*arg){
	stmmac_priv*priv=arg;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&priv->state_lock);
		while(!priv->stopping&&(!priv->opened||(!priv->rx_pending&&!stmmac_rx_ready(priv)))){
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
				index=priv->rx_cur;
				desc=&priv->rx_desc[index];
			if(stmmac_rx_owned(priv,desc)){
				spinlock_unlock_irqrestore(&priv->state_lock,flags);
				break;
			}
			buffer=&priv->rx_buf[index];
			length=stmmac_rx_length(priv,desc,&valid);
			priv->rx_active=true;
			spinlock_unlock_irqrestore(&priv->state_lock,flags);

			dma_sync_single_for_cpu(priv->dma_dev, buffer->dma,
						STMMAC_BUFFER_SIZE,
						DMA_FROM_DEVICE);
			/* DWMAC reports the trailing Ethernet FCS in the frame length. */
			if(length>=4)length-=4;
				if(valid&&length>=ETH_HLEN&&length<=priv->netdev->mtu+ETH_HLEN)
					(void)ethernet_receive(priv->netdev,buffer->cpu,length);
			else{
				uintn_t stat_flags=spinlock_lock_irqsave(&priv->netdev->lock);
				priv->netdev->stats.rx_errors++;
				priv->netdev->stats.rx_dropped++;
				spinlock_unlock_irqrestore(&priv->netdev->lock,stat_flags);
			}

			dma_sync_single_for_device(priv->dma_dev, buffer->dma,
						   STMMAC_BUFFER_SIZE,
						   DMA_FROM_DEVICE);
			flags=spinlock_lock_irqsave(&priv->state_lock);
			if(priv->opened){
				stmmac_init_rx_desc(priv,index);
				priv->rx_cur=(index+1)%STMMAC_RX_RING_SIZE;
				stmmac_desc_sync_device(priv,true);
				if (priv->hw->kick_rx)
					priv->hw->kick_rx(
						priv,
						priv->rx_desc_hw +
							index * sizeof(stmmac_desc));
			}
			priv->rx_active=false;
			wait_queue_wake_all(&priv->rx_wait);
			spinlock_unlock_irqrestore(&priv->state_lock,flags);
		}
	}
	return 0;
}

bool stmmac_irq(unsigned irq,void*arg){
	struct stmmac_irq_context *context = arg;
	stmmac_priv *priv = context ? context->priv : NULL;
	uint32_t status;
	uintn_t flags;
	(void)irq;
	if(unlikely(!priv||!priv->hw))return false;
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(!priv->opened){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		return false;
	}
	status = priv->hw->irq_status_masked ?
			 priv->hw->irq_status_masked(priv,
						     context->resource.causes) :
			 priv->hw->irq_status(priv);
	if(!status){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		return false;
	}
	if(status&STMMAC_IRQ_TX)stmmac_tx_reclaim_locked(priv);
	if(status&STMMAC_IRQ_RX){
		priv->rx_pending=true;
		wait_queue_wake_all(&priv->rx_wait);
	}
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	if(status&STMMAC_IRQ_FATAL){
		flags=spinlock_lock_irqsave(&priv->netdev->lock);
		priv->netdev->stats.rx_errors++;
		priv->netdev->stats.tx_errors++;
		spinlock_unlock_irqrestore(&priv->netdev->lock,flags);
	}
	return true;
}

static stmmac_priv*stmmac_from_netdev(net_device*dev){
	stmmac_priv**slot=dev?netdev_priv(dev):NULL;
	return slot?*slot:NULL;
}

void stmmac_adjust_link(net_device *dev, phy_device *phydev)
{
	stmmac_priv *priv = stmmac_from_netdev(dev);
	uintn_t flags;
	bool opened;
	int r;

	if (!priv || !phydev)
		return;
	r = mutex_lock_uninterruptible(&priv->link_lock);
	if (r)
		return;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	opened = priv->opened;
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	if (!opened)
		goto out;
	if (phydev->link && priv->plat->fix_mac_speed) {
		r = priv->plat->fix_mac_speed(priv, phydev->speed);
		if (r) {
			dev_warn(priv->dev, "cannot configure MAC clock for %d Mbps: %s",
					 phydev->speed, strerror(r));
			(void)netdev_set_carrier(dev, false);
			goto out;
		}
	}
	if (phydev->link && priv->hw->set_link)
		priv->hw->set_link(priv, phydev->speed, phydev->duplex);
	(void)netdev_set_carrier(dev, phydev->link &&
		!__atomic_load_n(&priv->io_error, __ATOMIC_ACQUIRE));
out:
	mutex_unlock(&priv->link_lock);
}

int stmmac_irq_enable_all(stmmac_priv *priv, bool enable)
{
	int first = 0;

	for (unsigned int i = 0; i < priv->irq_count; i++) {
		struct stmmac_irq_context *context = &priv->irqs[i];
		int r = 0;

		if (!context->claimed)
			continue;
		if (priv->platform_resources) {
			if (enable)
				irq_enable(context->resource.irq);
			else
				irq_disable(context->resource.irq);
		} else {
			r = irq_set_enabled_checked(context->resource.irq,
						    enable);
		}
		if (r && !first)
			first = r;
		if (r && enable)
			break;
	}
	return first;
}

int stmmac_quiesce(stmmac_priv *priv)
{
	uintn_t flags;
	int r, irq_error;

	flags = spinlock_lock_irqsave(&priv->state_lock);
	priv->opened = false;
	priv->rx_pending = false;
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	if (priv->netdev)
		(void)netdev_set_carrier(priv->netdev, false);
	irq_error = stmmac_irq_enable_all(priv, false);
	r = mutex_lock_uninterruptible(&priv->link_lock);
	if (r)
		return r;
	if (priv->hw_active) {
		if (priv->hw->quiesce) {
			__atomic_store_n(&priv->io_error, 0, __ATOMIC_RELEASE);
			r = priv->hw->quiesce(priv);
			if (!r)
				r = __atomic_load_n(&priv->io_error,
						    __ATOMIC_ACQUIRE);
			if (r) {
				mutex_unlock(&priv->link_lock);
				return r < 0 ? -r : r;
			}
		} else if (priv->platform_resources) {
			priv->hw->stop(priv);
		} else {
			mutex_unlock(&priv->link_lock);
			return ENOTSUP;
		}
		priv->hw_active = false;
	}
	mutex_unlock(&priv->link_lock);
	stmmac_wait_rx_idle(priv);
	return irq_error;
}

static int stmmac_open(net_device *dev)
{
	stmmac_priv *priv = stmmac_from_netdev(dev);
	uintn_t flags;
	int r, cleanup;

	if (!priv)
		return ENODEV;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	if (priv->opened) {
		spinlock_unlock_irqrestore(&priv->state_lock, flags);
		return 0;
	}
	if (priv->removing || priv->hw_active || priv->stopping ||
	    !priv->rx_desc || !priv->tx_desc) {
		spinlock_unlock_irqrestore(&priv->state_lock, flags);
		return EBUSY;
	}
	priv->rx_cur = priv->tx_head = priv->tx_tail = priv->tx_used = 0;
	for (unsigned int i = 0; i < STMMAC_RX_RING_SIZE; i++)
		stmmac_init_rx_desc(priv, i);
	for (unsigned int i = 0; i < STMMAC_TX_RING_SIZE; i++)
		stmmac_init_tx_desc(priv, i);
	stmmac_desc_sync_device(priv, true);
	stmmac_desc_sync_device(priv, false);
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	priv->hw_active = true;
	r = priv->hw->init(priv);
	if (r)
		goto fail;
	r = __atomic_load_n(&priv->io_error, __ATOMIC_ACQUIRE);
	if (r)
		goto fail;
	priv->hw->set_mac(priv, dev->dev_addr);
	priv->hw->set_filter(priv, dev->flags);
	if (priv->hw->start_checked) {
		r = priv->hw->start_checked(priv);
		if (r)
			goto fail;
	} else {
		priv->hw->start(priv);
	}
	r = __atomic_load_n(&priv->io_error, __ATOMIC_ACQUIRE);
	if (r)
		goto fail;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	priv->opened = true;
	priv->rx_pending = true;
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	r = stmmac_irq_enable_all(priv, true);
	if (r)
		goto fail;
	if (!priv->phydev) {
		r = ENODEV;
		goto fail;
	}
	r = phy_start(priv->phydev);
	if (r)
		goto fail;
	wait_queue_wake_all(&priv->rx_wait);
	return 0;
fail:
	flags = spinlock_lock_irqsave(&dev->lock);
	dev->stop_pending = true;
	spinlock_unlock_irqrestore(&dev->lock, flags);
	cleanup = stmmac_quiesce(priv);
	return cleanup ? cleanup : (r < 0 ? -r : r);
}

static int stmmac_stop(net_device *dev)
{
	stmmac_priv *priv = stmmac_from_netdev(dev);
	uintn_t flags;
	int r;

	if (!priv)
		return ENODEV;
	r = stmmac_quiesce(priv);
	if (r)
		return r;
	flags = spinlock_lock_irqsave(&priv->state_lock);
	if (priv->tx_desc)
		stmmac_tx_reclaim_locked(priv);
	spinlock_unlock_irqrestore(&priv->state_lock, flags);
	return priv->phydev ? phy_stop(priv->phydev) : 0;
}

static int stmmac_xmit(net_device*dev,const void*packet,size_t length){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	stmmac_desc*desc;
	stmmac_buffer*buffer;
	uintn_t flags;
	unsigned index;
	if(unlikely(!priv||!packet||length<ETH_HLEN||length>(size_t)dev->mtu+ETH_HLEN||length>STMMAC_BUFFER_SIZE))RET(EINVAL);
	flags=spinlock_lock_irqsave(&priv->state_lock);
	if(!priv->opened){
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		RET(ENETDOWN);
	}
	stmmac_tx_reclaim_locked(priv);
	if(priv->tx_used==STMMAC_TX_RING_SIZE){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&priv->state_lock,flags);
		RET(ENOSPC);
	}
	index=priv->tx_head;
	desc=&priv->tx_desc[index];
	buffer=&priv->tx_buf[index];
	memcpy(buffer->cpu,packet,length);
	dma_sync_single_for_device(priv->dma_dev, buffer->dma, length,
				   DMA_TO_DEVICE);
	if(priv->hw->descriptor_v4){
		desc->des0 = stmmac_low32(buffer->hw);
		desc->des1 = stmmac_high32(buffer->hw);
		desc->des2=((uint32_t)length&D4_TDES2_SIZE_MASK)|D4_TDES2_IOC;
		__atomic_thread_fence(__ATOMIC_RELEASE);
		desc->des3=((uint32_t)length&0x7fffU)|D4_TDES3_FIRST|
			D4_TDES3_LAST|D4_TDES3_OWN;
	}else{
		desc->des1=((uint32_t)length&TDES1_SIZE_MASK)|TDES1_FIRST|
			TDES1_LAST|TDES1_INTERRUPT|
			(index==STMMAC_TX_RING_SIZE-1?TDES1_END_RING:0);
		desc->des2 = stmmac_low32(buffer->hw);
		__atomic_thread_fence(__ATOMIC_RELEASE);
		desc->des0=TDES0_OWN;
	}
	stmmac_desc_sync_device(priv,false);
	priv->tx_head=(index+1)%STMMAC_TX_RING_SIZE;
	priv->tx_used++;
	if(priv->tx_used==STMMAC_TX_RING_SIZE)(void)netdev_tx_stop(dev);
	priv->hw->kick_tx(priv, priv->tx_desc_hw +
					priv->tx_head * sizeof(stmmac_desc));
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	return 0;
}

static int stmmac_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=ETH_MIN_MTU&&mtu<=ETH_DATA_LEN?0:EINVAL;
}

static int stmmac_set_mac(net_device*dev,const void*address,size_t length){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	if(unlikely(!priv||!address||length!=ETH_ALEN||!ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
	priv->hw->set_mac(priv,address);
	return 0;
}

static int stmmac_set_rx_mode(net_device*dev,uint32_t flags){
	stmmac_priv*priv=stmmac_from_netdev(dev);
	if(unlikely(!priv))RET(ENODEV);
	priv->hw->set_filter(priv,flags);
	return 0;
}

const net_device_ops stmmac_netdev_ops={
	.open=stmmac_open,
	.stop=stmmac_stop,
	.start_xmit=stmmac_xmit,
	.set_mtu=stmmac_set_mtu,
	.set_mac_address=stmmac_set_mac,
	.set_rx_mode=stmmac_set_rx_mode,
};
