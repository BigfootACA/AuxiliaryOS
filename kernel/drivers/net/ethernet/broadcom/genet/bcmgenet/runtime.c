#include "bcmgenet-private.h"

/*
 * GENET's interrupt line is a hard-IRQ entry point.  The receive path may
 * allocate memory, acquire protocol locks, and transmit replies, so it must
 * never be called from that entry point.  The IRQ handler masks the ring
 * causes and records them here; this worker drains the rings and unmasks the
 * causes after the bounded poll has completed.
 */
static int bcmgenet_rx_worker(void*arg){
	bcmgenet_priv*p=arg;
	for(;;){
		bool rx,tx;
		uintn_t flags;
		int r;
		flags=spinlock_lock_irqsave(&p->ring_lock);
		while(
			!p->worker_stopping&&
			(!p->running||(!p->rx_pending&&!p->tx_pending))
		){
			r=wait_queue_wait_guarded_irqsave(
				&p->event_wait,&p->ring_lock,&flags
			);
			if(r){
				spinlock_unlock_irqrestore(&p->ring_lock,flags);
				return r;
			}
		}
		if(p->worker_stopping){
			spinlock_unlock_irqrestore(&p->ring_lock,flags);
			break;
		}
		rx=p->rx_pending;
		tx=p->tx_pending;
		p->rx_pending=p->tx_pending=false;
		if(rx)p->rx_active=true;
		spinlock_unlock_irqrestore(&p->ring_lock,flags);

		if(tx){
			flags=spinlock_lock_irqsave(&p->ring_lock);
			if(p->running)bcmgenet_tx_reclaim_locked(p);
			spinlock_unlock_irqrestore(&p->ring_lock,flags);
		}
		if(rx)bcmgenet_rx_process(p);
		flags=spinlock_lock_irqsave(&p->ring_lock);
		if(rx){
			p->rx_active=false;
			wait_queue_wake_all(&p->event_wait);
		}
		if(p->running&&!p->worker_stopping){
			genet_write(
				p,GENET_INTRL2_1_OFF+INTRL2_CPU_MASK_CLEAR,
				UMAC_IRQ1_RX_RING0|UMAC_IRQ1_TX_RING0
			);
		}
		spinlock_unlock_irqrestore(&p->ring_lock,flags);
	}
	return 0;
}

bool bcmgenet_irq0(unsigned irq,void*arg){
	bcmgenet_priv*p=arg;
	uint32_t status;
	uintn_t flags;
	(void)irq;
	if(!p)return false;
	flags=spinlock_lock_irqsave(&p->ring_lock);
	if(!p->running){
		spinlock_unlock_irqrestore(&p->ring_lock,flags);
		return false;
	}
	status=genet_read(p,GENET_INTRL2_0_OFF+INTRL2_CPU_STAT)&
		~genet_read(p,GENET_INTRL2_0_OFF+INTRL2_CPU_MASK_STATUS);
	if(status)genet_write(p,GENET_INTRL2_0_OFF+INTRL2_CPU_CLEAR,status);
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	if(!status)return false;
	return true;
}

bool bcmgenet_irq1(unsigned irq,void*arg){
	bcmgenet_priv*p=arg;
	uint32_t status;
	uint32_t ring_status;
	uintn_t flags;
	(void)irq;
	if(!p)return false;
	flags=spinlock_lock_irqsave(&p->ring_lock);
	if(!p->running){
		spinlock_unlock_irqrestore(&p->ring_lock,flags);
		return false;
	}
	status=genet_read(p,GENET_INTRL2_1_OFF+INTRL2_CPU_STAT)&
		~genet_read(p,GENET_INTRL2_1_OFF+INTRL2_CPU_MASK_STATUS);
	if(!status){
		spinlock_unlock_irqrestore(&p->ring_lock,flags);
		return false;
	}
	ring_status=status&(UMAC_IRQ1_RX_RING0|UMAC_IRQ1_TX_RING0);
	/* Mask before clearing so a level-triggered cause cannot re-enter while
	 * the worker owns the ring.  A later unmask will replay any new cause. */
	if(ring_status)
		genet_write(p,GENET_INTRL2_1_OFF+INTRL2_CPU_MASK_SET,ring_status);
	genet_write(p,GENET_INTRL2_1_OFF+INTRL2_CPU_CLEAR,status);
	if(ring_status){
		if(ring_status&UMAC_IRQ1_TX_RING0)p->tx_pending=true;
		if(ring_status&UMAC_IRQ1_RX_RING0)p->rx_pending=true;
		wait_queue_wake_all(&p->event_wait);
	}
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	return true;
}

static void bcmgenet_adjust_link(net_device*dev,phy_device*phydev){
	bcmgenet_priv*p=dev?*(bcmgenet_priv**)netdev_priv(dev):NULL;
	uint32_t cmd,oob,speed;
	uintn_t flags;
	if(!p||!phydev)return;
	flags=spinlock_lock_irqsave(&p->ring_lock);
	if(!p->running){
		spinlock_unlock_irqrestore(&p->ring_lock,flags);
		(void)netdev_set_carrier(dev,phydev->link);
		return;
	}
	cmd=umac_read(p,UMAC_CMD);
	cmd&=~((CMD_SPEED_MASK<<CMD_SPEED_SHIFT)|CMD_HD_EN|
		CMD_RX_PAUSE_IGNORE|CMD_TX_PAUSE_IGNORE);
	if(phydev->speed==SPEED_1000)speed=CMD_SPEED_1000;
	else if(phydev->speed==SPEED_100)speed=CMD_SPEED_100;
	else speed=CMD_SPEED_10;
	cmd|=speed<<CMD_SPEED_SHIFT;
	if(phydev->duplex!=DUPLEX_FULL)cmd|=CMD_HD_EN|
		CMD_RX_PAUSE_IGNORE|CMD_TX_PAUSE_IGNORE;
	else{
		if(!phydev->pause)cmd|=CMD_RX_PAUSE_IGNORE;
		if(!phydev->pause&&!phydev->asym_pause)cmd|=CMD_TX_PAUSE_IGNORE;
	}
	umac_write(p,UMAC_CMD,cmd);
	oob=ext_read(p,EXT_RGMII_OOB_CTRL);
	if(phydev->link)oob|=RGMII_LINK;
	else oob&=~RGMII_LINK;
	ext_write(p,EXT_RGMII_OOB_CTRL,oob);
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	(void)netdev_set_carrier(dev,phydev->link);
}

static int bcmgenet_config_interface(bcmgenet_priv*p){
	phy_interface_t mode=p->phydev->interface;
	uint32_t port,oob=ext_read(p,EXT_RGMII_OOB_CTRL);
	switch(mode){
		case PHY_INTERFACE_MODE_INTERNAL:
			port=p->pdata->hw->version==GENET_V4?
				PORT_MODE_INT_GPHY:PORT_MODE_INT_EPHY;
			break;
		case PHY_INTERFACE_MODE_MII: port=PORT_MODE_EXT_EPHY;break;
		case PHY_INTERFACE_MODE_REVMII: port=PORT_MODE_EXT_RVMII_25;break;
		case PHY_INTERFACE_MODE_RGMII:
			oob|=ID_MODE_DIS;
			port=PORT_MODE_EXT_GPHY;
			break;
		case PHY_INTERFACE_MODE_RGMII_ID:
		case PHY_INTERFACE_MODE_RGMII_RXID:
		case PHY_INTERFACE_MODE_RGMII_TXID:
			port=PORT_MODE_EXT_GPHY;
			break;
		default:return EINVAL;
	}
	genet_write(p,GENET_SYS_OFF+SYS_PORT_CTRL,port);
	if(mode!=PHY_INTERFACE_MODE_INTERNAL){
		oob&=~OOB_DISABLE;
		oob&=~ID_MODE_DIS;
		if(mode==PHY_INTERFACE_MODE_RGMII)oob|=ID_MODE_DIS;
		if(p->pdata->hw->version<=GENET_V3)oob|=RGMII_MODE_EN_V123;
		else oob|=RGMII_MODE_EN;
	}
	ext_write(p,EXT_RGMII_OOB_CTRL,oob);
	return 0;
}

static int bcmgenet_open(net_device*dev){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	uint32_t cmd;
	uintn_t flags;
	int r;
	if(!p||p->running)return p?0:EINVAL;
	if(p->clock&&(r=clk_prepare_enable(p->clock))!=0)return r;
	bcmgenet_umac_init(p);
	bcmgenet_dma_init(p);
	if((r=irq_register(p->irq0,bcmgenet_irq0,p,"bcmgenet-0"))!=0)goto fail_dma;
	p->irq0_registered=true;
	if((r=irq_set_type(p->irq0,p->irq0_type))!=0)goto fail_irq0;
	if((r=irq_register(p->irq1,bcmgenet_irq1,p,"bcmgenet-rings"))!=0)goto fail_irq0;
	p->irq1_registered=true;
	if((r=irq_set_type(p->irq1,p->irq1_type))!=0)goto fail_irq1;
	flags=spinlock_lock_irqsave(&p->ring_lock);
	p->running=true;
	p->worker_stopping=false;
	p->rx_pending=p->tx_pending=false;
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	p->worker=task_create_kernel_ex(
		"bcmgenet-rx",bcmgenet_rx_worker,p,
		TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!p->worker)){
		r=errno?:ENOMEM;
		goto fail_running;
	}
	if(unlikely((r=task_start(p->worker))!=0)){
		task_free(p->worker);
		p->worker=NULL;
		goto fail_running;
	}
	genet_write(
		p,GENET_INTRL2_1_OFF+INTRL2_CPU_MASK_CLEAR,
		UMAC_IRQ1_RX_RING0|UMAC_IRQ1_TX_RING0
	);
	genet_write(
		p,GENET_INTRL2_0_OFF+INTRL2_CPU_MASK_CLEAR,
		UMAC_IRQ_LINK_UP|UMAC_IRQ_LINK_DOWN|UMAC_IRQ_MDIO_DONE|UMAC_IRQ_MDIO_ERROR
	);
	irq_enable(p->irq0);
	irq_enable(p->irq1);
	cmd=umac_read(p,UMAC_CMD)|CMD_TX_EN|CMD_RX_EN;
	umac_write(p,UMAC_CMD,cmd);
	if((r=phy_start(p->phydev))!=0)goto fail_running;
	return 0;
fail_running:
	flags=spinlock_lock_irqsave(&p->ring_lock);
	p->running=false;
	p->worker_stopping=true;
	wait_queue_wake_all(&p->event_wait);
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	irq_disable(p->irq1);
	irq_disable(p->irq0);
	bcmgenet_wait_rx_idle(p);
	umac_write(p,UMAC_CMD,umac_read(p,UMAC_CMD)&~(CMD_TX_EN|CMD_RX_EN));
	bcmgenet_intr_disable(p);
	if(p->irq1_registered){
		(void)irq_unregister_handler(p->irq1,bcmgenet_irq1,p);
		p->irq1_registered=false;
	}
	if(p->irq0_registered){
		(void)irq_unregister_handler(p->irq0,bcmgenet_irq0,p);
		p->irq0_registered=false;
	}
	if(p->worker){
		(void)task_join(p->worker,NULL);
		p->worker=NULL;
	}
	goto fail_dma;
fail_irq1:
	(void)irq_unregister_handler(p->irq1,bcmgenet_irq1,p);
	p->irq1_registered=false;
fail_irq0:
	(void)irq_unregister_handler(p->irq0,bcmgenet_irq0,p);
	p->irq0_registered=false;
fail_dma:
	bcmgenet_dma_disable(p);
	if(p->clock)clk_disable_unprepare(p->clock);
	return r;
}

static int bcmgenet_stop(net_device*dev){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	uintn_t flags;
	if(!p||!p->running)return 0;
	flags=spinlock_lock_irqsave(&p->ring_lock);
	p->running=false;
	p->worker_stopping=true;
	wait_queue_wake_all(&p->event_wait);
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	irq_disable(p->irq1);
	irq_disable(p->irq0);
	bcmgenet_wait_rx_idle(p);
	umac_write(p,UMAC_CMD,umac_read(p,UMAC_CMD)&~(CMD_RX_EN|CMD_TX_EN));
	bcmgenet_intr_disable(p);
	if(p->irq1_registered)irq_unregister_handler(p->irq1,bcmgenet_irq1,p);
	if(p->irq0_registered)irq_unregister_handler(p->irq0,bcmgenet_irq0,p);
	p->irq1_registered=p->irq0_registered=false;
	(void)phy_stop(p->phydev);
	if(p->worker){
		(void)task_join(p->worker,NULL);
		p->worker=NULL;
	}
	bcmgenet_dma_disable(p);
	flags=spinlock_lock_irqsave(&p->ring_lock);
	p->rx_pending=p->tx_pending=false;
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	(void)netdev_set_carrier(dev,false);
	if(p->clock)clk_disable_unprepare(p->clock);
	return 0;
}

static int bcmgenet_start_xmit(net_device*dev,const void*packet,size_t length){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	const bcmgenet_hw_params*h;
	unsigned index;
	uint32_t status;
	if(!p||!packet||length<14||length>dev->mtu+14U)
		RET(EINVAL);
	if(length+GENET_STATUS_LEN>GENET_TX_BUF_LEN)RET(EMSGSIZE);
	h=p->pdata->hw;
	uintn_t flags=spinlock_lock_irqsave(&p->ring_lock);
	if(!p->running){
		spinlock_unlock_irqrestore(&p->ring_lock,flags);
		RET(ENETDOWN);
	}
	bcmgenet_tx_reclaim_locked(p);
	if(p->tx_used>=GENET_DESC_COUNT-1U){
		(void)netdev_tx_stop(dev);
		spinlock_unlock_irqrestore(&p->ring_lock,flags);
		RET(ENOSPC);
	}
	index=p->tx_prod%GENET_DESC_COUNT;
	memzero(p->tx[index].cpu,GENET_STATUS_LEN);
	memcpy(p->tx[index].cpu+GENET_STATUS_LEN,packet,length);
	dma_sync_single_for_device(
		p->device,p->tx[index].dma,GENET_STATUS_LEN+length,DMA_TO_DEVICE
	);
	status=(uint32_t)(length+GENET_STATUS_LEN)<<DMA_BUFLENGTH_SHIFT;
	status|=DMA_SOP|DMA_EOP|DMA_TX_APPEND_CRC|
		((uint32_t)h->qtag_mask<<7);
	descriptor_status(p,true,index,status);
	p->tx_prod=(uint16_t)((p->tx_prod+1U)&DMA_RW_INDEX_MASK);
	p->tx_used++;
	if(p->tx_used>=GENET_DESC_COUNT-1U)(void)netdev_tx_stop(dev);
	genet_write(p,ring_reg(p,true,h->dma_prod_index),p->tx_prod);
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	return 0;
}

static int bcmgenet_set_mtu(net_device*dev,uint32_t mtu){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	uintn_t flags;
	if(!p||mtu<68||mtu>1500)RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->ring_lock);
	if(p->running)umac_write(p,UMAC_MAX_FRAME_LEN,mtu+38U);
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	return 0;
}

static int bcmgenet_set_mac(net_device*dev,const void*address,size_t length){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	uintn_t flags;
	if(!p||length!=6||!ethernet_address_valid(address))RET(EINVAL);
	flags=spinlock_lock_irqsave(&p->ring_lock);
	if(p->running)bcmgenet_mac_address(p,address);
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
	return 0;
}

static int bcmgenet_set_rx_mode(net_device*dev,uint32_t flags){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	uint32_t cmd;
	uintn_t lock_flags;
	if(!p)return EINVAL;
	lock_flags=spinlock_lock_irqsave(&p->ring_lock);
	if(!p->running){
		spinlock_unlock_irqrestore(&p->ring_lock,lock_flags);
		return 0;
	}
	cmd=umac_read(p,UMAC_CMD);
	if(flags&(NETDEV_F_PROMISC|NETDEV_F_ALLMULTI))cmd|=CMD_PROMISC;
	else cmd&=~CMD_PROMISC;
	umac_write(p,UMAC_CMD,cmd);
	spinlock_unlock_irqrestore(&p->ring_lock,lock_flags);
	return 0;
}

static const net_device_ops bcmgenet_netdev_ops={
	.open=bcmgenet_open,
	.stop=bcmgenet_stop,
	.start_xmit=bcmgenet_start_xmit,
	.set_mtu=bcmgenet_set_mtu,
	.set_mac_address=bcmgenet_set_mac,
	.set_rx_mode=bcmgenet_set_rx_mode,
};

static void bcmgenet_read_mac(bcmgenet_priv*p,uint8_t mac[6]){
	fdt tree=of_node_get_fdt(&p->device->of);
	const uint8_t*prop=NULL;
	int len=0;
	uint32_t a,b;
	if(tree)prop=fdt_getprop(tree,p->device->of.node,"local-mac-address",&len);
	if((!prop||len!=6)&&tree)
		prop=fdt_getprop(tree,p->device->of.node,"mac-address",&len);
	if(prop&&len==6)memcpy(mac,prop,6);
	else{
		a=umac_read(p,UMAC_MAC0);
		b=umac_read(p,UMAC_MAC1);
		mac[0]=(uint8_t)(a>>24);
		mac[1]=(uint8_t)(a>>16);
		mac[2]=(uint8_t)(a>>8);
		mac[3]=(uint8_t)a;
		mac[4]=(uint8_t)(b>>8);
		mac[5]=(uint8_t)b;
	}
	if(!ethernet_address_valid(mac)){
		uint64_t seed=p->device->res?p->device->res->real:(uintptr_t)p;
		mac[0]=0x02;
		mac[1]=0x42;
		mac[2]=(uint8_t)(seed>>24);
		mac[3]=(uint8_t)(seed>>16);
		mac[4]=(uint8_t)(seed>>8);
		mac[5]=(uint8_t)seed;
	}
}

int bcmgenet_probe(device*device){
	bcmgenet_priv*p;
	net_device*netdev=NULL;
	uint8_t mac[6];
	uint64_t required;
	int r;
	if(!device||!(p=device->data)||!device->res||!device->of.match||!device->of.match->data)RET(EINVAL);
	p->device=device;
	p->pdata=device->of.match->data;
	p->base=(uint8_t*)(uintptr_t)device->res->base;
	spinlock_init(&p->ring_lock);
	p->event_wait=(wait_queue)wait_queue_initiator("bcmgenet-rx");
	p->rx_pending=p->tx_pending=p->worker_stopping=p->rx_active=false;
	p->running=p->irq0_registered=p->irq1_registered=false;
	p->worker=NULL;
	required=p->pdata->hw->tdma_offset+
		GENET_DESC_COUNT*p->pdata->hw->words_per_bd*4U+DMA_RINGS_SIZE+0x100U;
	if(device->res->length<required)RET(EINVAL);
	if((r=of_irq_get(&device->of,0,&p->irq0,&p->irq0_type))!=0)return r;
	if((r=of_irq_get(&device->of,1,&p->irq1,&p->irq1_type))!=0)return r;
	p->clock=clk_get_optional(device,"enet");
	if(!p->clock&&errno)return errno;
	if(p->clock&&(r=clk_prepare_enable(p->clock))!=0)goto fail_clock;
	if((r=bcmgenet_alloc_buffers(p))!=0)goto fail_enabled;
	if((r=bcmgenet_mdio_register(p))!=0)goto fail_buffers;
	if(!(netdev=netdev_alloc(sizeof(bcmgenet_priv*),"eth%d",&bcmgenet_netdev_ops))){
		r=ENOMEM;
		goto fail_mdio;
	}
	*(bcmgenet_priv**)netdev_priv(netdev)=p;
	netdev->parent=device;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=1500;
	p->netdev=netdev;
	bcmgenet_read_mac(p,mac);
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0)goto fail_netdev;
	if(!(p->phydev=of_phy_connect(device,netdev,p->mdiobus,bcmgenet_adjust_link))){
		r=errno?:ENODEV;
		goto fail_netdev;
	}
	if((r=bcmgenet_config_interface(p))!=0)goto fail_netdev;
	if((r=netdev_register(netdev))!=0)goto fail_netdev;
	(void)netdev_set_carrier(netdev,false);
	if(p->clock)clk_disable_unprepare(p->clock);
	dev_info(
		device,"GENET v%u %s at 0x%"FMT_HN" irq %u/%u",
		(unsigned)p->pdata->hw->version,netdev->name,(uintn_t)p->base,p->irq0,p->irq1
	);
	return 0;
fail_netdev:
	if(p->phydev){
		phy_disconnect(p->phydev);
		phy_device_put(p->phydev);
	}
	p->phydev=NULL;
	p->netdev=NULL;
	netdev_put(netdev);
fail_mdio:
	(void)bcmgenet_mdio_unregister(p);
fail_buffers:
	bcmgenet_free_buffers(p);
fail_enabled:
	if(p->clock)clk_disable_unprepare(p->clock);
fail_clock:
	clk_put(p->clock);
	p->clock=NULL;
	return r;
}
