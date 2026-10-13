#define TAG "stmmac"
#include"stmmac-core.h"

static int stmmac_mdio_read(mii_bus*bus,int addr,int reg){
	stmmac_priv*priv=bus?bus->private:NULL;
	if(priv&&priv->hw->mdio_read)return priv->hw->mdio_read(priv,addr,reg);
	return -ENODEV;
}

static int stmmac_mdio_write(mii_bus*bus,int addr,int reg,uint16_t value){
	stmmac_priv*priv=bus?bus->private:NULL;
	if(priv&&priv->hw->mdio_write)
		return priv->hw->mdio_write(priv,addr,reg,value);
	return -ENODEV;
}

static bool stmmac_find_mdio_node(device*dev,of_node*out){
	fdt tree;
	const char*property=NULL;
	const char*managed;
	uint32_t phandle;
	int child,length,parent;
	if(!dev||!out)return false;
	*out=dev->of;
	if(!(tree=of_node_get_fdt(&dev->of)))return true;
	if(fdt_getprop(tree,dev->of.node,"phy-handle",&length))
		property="phy-handle";
	else if(fdt_getprop(tree,dev->of.node,"phy",&length))property="phy";
	if(property){
		of_node phy;
		if(
			of_read_u32(&dev->of,property,&phandle)!=0||!phandle||
			of_find_node_by_phandle(&dev->of,phandle,&phy)!=0||
			(parent=fdt_parent_offset(tree,phy.node))<0
		)return false;
		if(parent==dev->of.node){
			*out=dev->of;
			return true;
		}
		if(fdt_parent_offset(tree,parent)==dev->of.node){
			*out=(of_node){
				.fdt=phy.fdt,
				.node=parent,
			};
			return true;
		}
		/* Resolve an external PHY globally; never access it via DWMAC MDIO. */
		return false;
	}
	fdt_for_each_subnode(child,tree,dev->of.node){
		of_node node={
			.fdt=dev->of.fdt,
			.node=child,
		};
		if(of_is_enabled(&node)&&of_is_compatible(&node,"snps,dwmac-mdio")){
			*out=node;
			return true;
		}
	}
	if(fdt_subnode_offset(tree,dev->of.node,"fixed-link")>=0||fdt_getprop(tree,dev->of.node,"fixed-link",&length))return false;
	managed=fdt_getprop(tree,dev->of.node,"managed",&length);
	if(managed&&length==(int)sizeof("in-band-status")&&!memcmp(managed,"in-band-status",sizeof("in-band-status")))return false;
	/* Legacy firmware may place PHY children directly below the MAC or rely
	 * on an anonymous scan of the controller's internal MDIO bus. */
	return true;
}

static bool stmmac_has_inband_link(device*dev){
	char*managed;
	bool inband;
	if(!dev)return false;
	managed=of_read_string(&dev->of,"managed",NULL);
	inband=managed&&!strcmp(managed,"in-band-status");
	free(managed);
	return inband;
}

static int stmmac_alloc_dma(stmmac_priv*priv){
	size_t rx_bytes=STMMAC_RX_RING_SIZE*sizeof(stmmac_desc);
	size_t tx_bytes=STMMAC_TX_RING_SIZE*sizeof(stmmac_desc);
	priv->rx_desc=dma_alloc_coherent(priv->dev,rx_bytes,&priv->rx_desc_dma);
	priv->tx_desc=dma_alloc_coherent(priv->dev,tx_bytes,&priv->tx_desc_dma);
	if(!priv->rx_desc||!priv->tx_desc)goto fail;
	if(!stmmac_dma_address_ok(priv,priv->rx_desc_dma)||!stmmac_dma_address_ok(priv,priv->tx_desc_dma))goto fail;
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
		dma_free_coherent(priv->dev,STMMAC_BUFFER_SIZE,priv->tx_buf[i].cpu,priv->tx_buf[i].dma);
		priv->tx_buf[i].cpu=NULL;
	}
	for(unsigned i=0;i<STMMAC_RX_RING_SIZE;i++)if(priv->rx_buf[i].cpu){
		dma_free_coherent(priv->dev,STMMAC_BUFFER_SIZE,priv->rx_buf[i].cpu,priv->rx_buf[i].dma);
		priv->rx_buf[i].cpu=NULL;
	}
	if(priv->tx_desc){
		dma_free_coherent(priv->dev,STMMAC_TX_RING_SIZE*sizeof(stmmac_desc),priv->tx_desc,priv->tx_desc_dma);
		priv->tx_desc=NULL;
	}
	if(priv->rx_desc){
		dma_free_coherent(priv->dev,STMMAC_RX_RING_SIZE*sizeof(stmmac_desc),priv->rx_desc,priv->rx_desc_dma);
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
	bool inband,local_mdio;
	int r,cleanup,phy_error;
	if(unlikely(!dev||!dev->data||!dev->res||dev->res->length<0x1000||!plat||!plat->ops))RET(EINVAL);
	priv=dev->data;
	priv->dev=dev;
	priv->base=(uint8_t*)(uintptr_t)dev->res->base;
	priv->plat=plat;
	priv->hw=plat->ops;
	priv->glue=NULL;
	spinlock_init(&priv->state_lock);
	priv->rx_wait=(wait_queue)wait_queue_initiator("stmmac-rx");
	priv->rx_cur=priv->tx_head=priv->tx_tail=priv->tx_used=0;
	priv->opened=priv->rx_pending=priv->rx_active=priv->stopping=false;
	priv->irq_claimed=priv->clock_enabled=false;
	priv->rx_worker=NULL;
	if((r=of_irq_get(&dev->of,0,&irq,&irq_type))!=0)return r;
	priv->irq=irq;
	priv->irq_type=irq_type;
	priv->clock=clk_get_optional(dev,"stmmaceth");
	if(!priv->clock&&errno)return errno;
	if(!priv->clock){
		priv->clock=clk_get_optional(dev,NULL);
		if(!priv->clock&&errno)return errno;
	}
	if(priv->clock){
		if((r=clk_prepare_enable(priv->clock))!=0)goto fail_clock;
		priv->clock_enabled=true;
	}
	priv->reset=reset_control_get_optional(dev,"stmmaceth");
	if(!priv->reset&&errno){
		r=errno;
		goto fail_release;
	}
	if(priv->reset&&(r=reset_control_reset(priv->reset))!=0)goto fail_release;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail_release;
	if(plat->setup&&(r=plat->setup(priv))!=0)goto fail_release;
	if((r=priv->hw->reset(priv))!=0){
		if(r<0)r=-r;
		goto fail_release;
	}
	if((r=stmmac_alloc_dma(priv))!=0)goto fail_release;
	if((r=irq_register(irq,stmmac_irq,priv,"stmmac"))!=0)goto fail_release;
	priv->irq_claimed=true;
	if((r=irq_set_type(irq,irq_type))!=0)goto fail_release;
	local_mdio=stmmac_find_mdio_node(dev,&mdio_node);
	if(local_mdio){
		priv->mdiobus=mdiobus_alloc();
		if(unlikely(!priv->mdiobus)){
			r=ENOMEM;
			goto fail_release;
		}
		priv->mdiobus->parent=dev;
		priv->mdiobus->private=priv;
		priv->mdiobus->read=stmmac_mdio_read;
		priv->mdiobus->write=stmmac_mdio_write;
		strlcpy(priv->mdiobus->name,"stmmac MDIO",sizeof(priv->mdiobus->name));
		snprintf(priv->mdiobus->id,sizeof(priv->mdiobus->id),"%s-mdio",dev->id);
		priv->mdiobus->of_node=mdio_node;
		if((r=mdiobus_register(priv->mdiobus))!=0)goto fail_release;
	}
	netdev=netdev_alloc(sizeof(stmmac_priv*),"eth%d",&stmmac_netdev_ops);
	if(unlikely(!netdev)){
		r=ENOMEM;
		goto fail_release;
	}
	*(stmmac_priv**)netdev_priv(netdev)=priv;
	priv->netdev=netdev;
	netdev->parent=dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=ETH_DATA_LEN;
	stmmac_read_mac(priv,mac);
	if((r=netdev_set_address(netdev,mac,ETH_ALEN))!=0)goto fail_release;
	priv->phydev=of_phy_connect(dev,netdev,priv->mdiobus,stmmac_adjust_link);
	phy_error=priv->phydev?0:(errno?:ENODEV);
	inband=stmmac_has_inband_link(dev);
	if(!priv->phydev){
		r=inband?ENOTSUP:phy_error;
		goto fail_release;
	}
	if((r=netdev_register(netdev))!=0)goto fail_release;
	priv->rx_worker=task_create_kernel_ex("stmmac-rx",stmmac_rx_worker,priv,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!priv->rx_worker)){
		r=errno?:ENOMEM;
		goto fail_release;
	}
	if((r=task_start(priv->rx_worker))!=0){
		task_free(priv->rx_worker);
		priv->rx_worker=NULL;
		goto fail_release;
	}
	if((r=netdev_set_up(netdev,true))!=0)goto fail_release;
	dev_info(
		dev,
		"%s %s at 0x%"FMT_H64" irq %u, MAC %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,
		priv->hw->name,
		dev->res->real,
		irq,
		mac[0],
		mac[1],
		mac[2],
		mac[3],
		mac[4],
		mac[5]
	);
	return 0;
fail_release:
	cleanup=stmmac_remove(dev);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
fail_clock:
	clk_put(priv->clock);
	priv->clock=NULL;
	return r;
}

int stmmac_remove(device*dev){
	stmmac_priv*priv=dev?dev->data:NULL;
	net_device*netdev;
	uintn_t flags;
	int r;
	if(unlikely(!priv))return EINVAL;
	netdev=priv->netdev;
	if(netdev&&netdev->registered&&(r=netdev_unregister(netdev))!=0)return r;
	flags=spinlock_lock_irqsave(&priv->state_lock);
	priv->opened=false;
	priv->rx_pending=false;
	priv->stopping=true;
	wait_queue_wake_all(&priv->rx_wait);
	spinlock_unlock_irqrestore(&priv->state_lock,flags);
	stmmac_wait_rx_idle(priv);
	if(priv->rx_worker){
		if((r=task_join(priv->rx_worker,NULL))!=0)return r;
		priv->rx_worker=NULL;
	}
	if(priv->phydev){
		if((r=phy_disconnect(priv->phydev))!=0)return r;
		phy_device_put(priv->phydev);
		priv->phydev=NULL;
	}
	if(priv->mdiobus){
		if((priv->mdiobus->registered||priv->mdiobus->unregistering)&&(r=mdiobus_unregister(priv->mdiobus))!=0)return r;
		mdiobus_free(priv->mdiobus);
		priv->mdiobus=NULL;
	}
	if(priv->irq_claimed){
		if((r=irq_unregister_handler(priv->irq,stmmac_irq,priv))!=0&&r!=ENOENT)return r;
		priv->irq_claimed=false;
	}
	stmmac_free_dma(priv);
	if(priv->plat&&priv->plat->teardown&&(r=priv->plat->teardown(priv))!=0)return r;
	if(priv->plat&&priv->plat->cleanup)priv->plat->cleanup(priv);
	reset_control_put(priv->reset);
	priv->reset=NULL;
	if(priv->clock_enabled){
		clk_disable_unprepare(priv->clock);
		priv->clock_enabled=false;
	}
	clk_put(priv->clock);
	priv->clock=NULL;
	if(netdev)*(stmmac_priv**)netdev_priv(netdev)=NULL;
	priv->netdev=NULL;
	if(netdev)netdev_put(netdev);
	return 0;
}
