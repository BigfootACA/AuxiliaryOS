#include "e1000-main-private.h"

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
	.vendor=E1000_VENDOR_ID,\
	.device=(_device),\
	.subvendor=PCI_ANY_ID,\
	.subdevice=PCI_ANY_ID,\
	.driver_data=(_type),\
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
	a->pdev=pdev;
	a->irq=-1;
	spinlock_init(&a->ring_lock);
	a->worker_wait=(wait_queue)wait_queue_initiator("e1000-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if(!(pdev->resource[E1000_BAR].flags&PCI_RESOURCE_MEM)||pci_resource_len(pdev,E1000_BAR)<E1000_MMIO_MIN){
		r=ENODEV;
		goto disable;
	}
	a->hw_addr=pci_iomap(pdev,E1000_BAR);
	if(!a->hw_addr){
		r=ENODEV;
		goto disable;
	}
	a->mmio_size=pci_resource_len(pdev,E1000_BAR);
	a->dma_dev=pci_dma_device(pdev);
	if((r=e1000_identify(a,id->driver_data))!=0)goto disable;
	pci_set_master(pdev);
	if((r=e1000_reset(a))!=0)goto disable;
	r=e1000_read_mac(a,mac);
	if(r==EILSEQ){
		log_warn("%s: EEPROM checksum invalid, using valid station address",pdev->name);
		r=0;
	}
	if(r!=0)goto disable;
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){
		r=count?:ENOSPC;
		goto disable;
	}
	a->irq_vector_allocated=true;
	if((r=pci_irq_vector(pdev,0))<0){
		r=-r;
		goto vectors;
	}
	a->irq=(unsigned)r;
	netdev=netdev_alloc(sizeof(e1000_adapter*),"eth%d",&e1000_netdev_ops);
	if(!netdev){
		r=ENOMEM;
		goto vectors;
	}
	*(e1000_adapter**)netdev_priv(netdev)=a;
	netdev->parent=a->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=E1000_ETH_MAX_MTU;
	netdev->tx_queue_len=E1000_RING_SIZE-1;
	a->netdev=netdev;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0)goto netdev;
	if((r=netdev_register(netdev))!=0)goto netdev;
	pci_set_drvdata(pdev,a);
	(void)netdev_set_carrier(netdev,false);
	if((r=netdev_set_up(netdev,true))!=0)goto registered;
	log_info(
		"%s: Intel 8254x %s at BAR0=%p irq %d, %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,e1000_read(a,E1000_STATUS)&E1000_STATUS_PCIX_MODE?"PCI-X":"PCI",
		a->hw_addr,a->irq,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]
	);
	return 0;
registered:
	/* A failed open may have lost the reset race after DMA was published.
	 * Keep the registered, down adapter as the owner so PCI teardown can retry
	 * quiesce instead of detaching its IOMMU domain underneath live rings. */
	if(a->rx_desc||a->tx_desc||a->rx_buffers||a->tx_buffers){
		log_error("%s: retaining failed-open DMA ownership",pdev->name);
		return 0;
	}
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

static int e1000_pci_quiesce(pci_dev*pdev){
	e1000_adapter*a=pci_get_drvdata(pdev);
	bool dma_safe=false;
	uint16_t command;
	int r;
	if(!a)return 0;
	if(a->netdev&&a->netdev->registered&&(r=netdev_set_up(a->netdev,false))!=0)return r;
	if(a->rx_desc||a->tx_desc||a->rx_buffers||a->tx_buffers){
		r=e1000_quiesce_dma(a,&dma_safe);
		if(r||!dma_safe)return r?:EBUSY;
		e1000_free_rings(a);
		return 0;
	}
	pci_clear_master(pdev);
	CHKRET(pci_read_config_word(pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
}

static void e1000_remove(pci_dev*pdev){
	e1000_adapter*a=pci_get_drvdata(pdev);
	if(!a)return;
	__atomic_store_n(&a->removing,true,__ATOMIC_RELEASE);
	if(a->netdev&&a->netdev->registered)(void)netdev_unregister(a->netdev);
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(a->irq_vector_allocated)pci_free_irq_vectors(pdev);
	WARN_ON(a->rx_desc||a->tx_desc||a->rx_buffers||a->tx_buffers);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(a->netdev)netdev_put(a->netdev);
	free(a);
}

static pci_driver e1000_driver={
	.name="e1000",
	.id_table=e1000_pci_ids,
	.probe=e1000_probe,
	.quiesce=e1000_pci_quiesce,
	.remove=e1000_remove,
};

REGISTER_PCI_DRIVER(e1000_driver);
