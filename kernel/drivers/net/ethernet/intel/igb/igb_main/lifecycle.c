#include "igb-main-private.h"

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
		log_warn("igb: %s did not expose a Clause 22 PHY",adapter->pdev->name);
		return 0;
	}
	if(adapter->media==IGB_MEDIA_SGMII)interface=PHY_INTERFACE_MODE_SGMII;
	if((r=phy_connect_direct(adapter->netdev,candidate,igb_adjust_link,interface))!=0){
		phy_device_put(candidate);
		log_warn("igb: %s PHY attach failed: %s",adapter->pdev->name,strerror(r));
		return 0;
	}
	adapter->phydev=candidate;
	return 0;
}

int igb_release(igb_adapter*adapter,bool quiesced){
	uintn_t flags;
	bool dma_safe=false;
	int r;
	if(!adapter)return 0;
	if(adapter->netdev&&adapter->netdev->registered)(void)netdev_unregister(adapter->netdev);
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
	if(adapter->netdev){
		netdev_put(adapter->netdev);
		adapter->netdev=NULL;
	}
	if(adapter->ring[0].rx_desc||adapter->ring[0].tx_desc){
		if(!quiesced){
			r=igb_quiesce_dma(adapter,&dma_safe);
			if(r||!dma_safe)return r?:EBUSY;
		}
		igb_free_dma(adapter);
	}else pci_clear_master(adapter->pdev);
	if(adapter->io){
		uint32_t value=igb_read(adapter,IGB_REG_CTRL_EXT)&~IGB_CTRL_EXT_DRV_LOAD;
		igb_write(adapter,IGB_REG_CTRL_EXT,value);
		igb_irq_hw_disable(adapter);
	}
	if(adapter->pdev&&adapter->pdev->irq_mode)pci_free_irq_vectors(adapter->pdev);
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
	return 0;
}

int igb_probe(pci_dev*pdev,const struct pci_device_id*id){
	igb_adapter*adapter;
	net_device*netdev;
	const igb_info*info;
	int count;
	int r;
	if(unlikely(!pdev||!id||!id->driver_data))RET(EINVAL);
	if(unlikely(!irq_is_ready()))RET(EPROBE_DEFER);
	info=(const igb_info*)id->driver_data;
	if(unlikely(!(adapter=zalloc(sizeof(*adapter)))))RET(ENOMEM);
	adapter->pdev=pdev;
	adapter->info=info;
	adapter->irq=UINT_MAX;
	adapter->dma_dev=igb_dma_device(pdev);
	spinlock_init(&adapter->state_lock);
	adapter->work_wait=(wait_queue)wait_queue_initiator("igb-work");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	adapter->device_enabled=true;
	pci_set_master(pdev);
	if(!(pdev->resource[IGB_BAR].flags&PCI_RESOURCE_MEM)||pci_resource_len(pdev,IGB_BAR)<IGB_BAR_MIN_SIZE){
		r=ENODEV;
		goto fail;
	}
	adapter->io=pci_iomap(pdev,IGB_BAR);
	if(!adapter->io){
		r=ENODEV;
		goto fail;
	}
	if((r=igb_hw_reset(adapter))!=0)goto fail;
	adapter->reset_done=true;
	adapter->media=igb_detect_media(adapter);
	igb_read_mac(adapter,adapter->mac);
	/* Use the PCI INTx path until the shared MSI-X domain can reliably route
	 * igb's EICR notifications on every host controller. */
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_LEGACY);
	if(count!=1){
		r=count?:ENOSPC;
		goto fail;
	}
	if((r=pci_irq_vector(pdev,0))<0){
		r=-r;
		goto fail;
	}
	adapter->irq=(unsigned)r;
	if((r=igb_alloc_dma(adapter))!=0)goto fail;
	if((r=irq_register(adapter->irq,igb_interrupt,adapter,"igb"))!=0)goto fail;
	adapter->irq_registered=true;
	igb_core_irq_disable(adapter);
	netdev=netdev_alloc(sizeof(igb_adapter*),"eth%d",&igb_netdev_ops);
	if(unlikely(!netdev)){
		r=ENOMEM;
		goto fail;
	}
	*(igb_adapter**)netdev_priv(netdev)=adapter;
	adapter->netdev=netdev;
	netdev->parent=adapter->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=ETH_DATA_LEN;
	netdev->tx_queue_len=IGB_RING_SIZE-1U;
	if((r=netdev_set_address(netdev,adapter->mac,ETH_ALEN))!=0)goto fail;
	if((r=netdev_register(netdev))!=0)goto fail;
	if((r=igb_setup_mdio(adapter))!=0)goto fail;
	adapter->worker=task_create_kernel_ex(
		"igb-rx",igb_worker,adapter,TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!adapter->worker)){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(adapter->worker))!=0){
		task_free(adapter->worker);
		adapter->worker=NULL;
		goto fail;
	}
	pci_set_drvdata(pdev,adapter);
	if((r=netdev_set_up(netdev,true))!=0)goto fail;
	log_info(
		"igb: %s %s, %s, %u/%u queue pair, IRQ %u (%s), MAC %02x:%02x:%02x:%02x:%02x:%02x",
		pdev->name,info->name,
		adapter->media==IGB_MEDIA_COPPER?"copper":adapter->media==IGB_MEDIA_SGMII?"SGMII":"SerDes",
		IGB_ACTIVE_QUEUE_PAIRS,info->max_queues,adapter->irq,
		pdev->irq_mode==PCI_IRQ_MSIX?"MSI-X":pdev->irq_mode==PCI_IRQ_MSI?"MSI":"INTx",
		adapter->mac[0],adapter->mac[1],adapter->mac[2],adapter->mac[3],adapter->mac[4],adapter->mac[5]
	);
	return 0;
fail:
	{
		int cleanup=igb_release(adapter,false);
		if(cleanup){
			log_error("igb: %s retaining failed-probe DMA ownership",pdev->name);
			pci_set_drvdata(pdev,adapter);
			return 0;
		}
	}
	return r;
}

int igb_pci_quiesce(pci_dev*pdev){
	igb_adapter*adapter=pci_get_drvdata(pdev);
	bool dma_safe=false;
	uint16_t command;
	int r;
	if(!adapter)return 0;
	if(adapter->netdev&&adapter->netdev->registered&&(r=netdev_set_up(adapter->netdev,false))!=0)return r;
	if(adapter->ring[0].rx_desc||adapter->ring[0].tx_desc){
		r=igb_quiesce_dma(adapter,&dma_safe);
		if(r||!dma_safe)return r?:EBUSY;
		igb_free_dma(adapter);
		return 0;
	}
	pci_clear_master(pdev);
	CHKRET(pci_read_config_word(pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}
