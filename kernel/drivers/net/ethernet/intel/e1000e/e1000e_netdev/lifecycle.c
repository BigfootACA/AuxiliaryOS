#include "e1000e-netdev-private.h"

static int e1000e_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=ETH_MIN_MTU&&mtu<=ETH_DATA_LEN?0:EINVAL;
}

static int e1000e_set_mac(net_device*dev,const void*address,size_t length){
	e1000e_priv*priv=e1000e_from_netdev(dev);
	uintn_t flags;
	if(unlikely(!priv||!address||length!=ETH_ALEN||!ethernet_address_valid(address)))RET(EADDRNOTAVAIL);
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
	return pci_dma_device(pdev);
}

static void e1000e_local_mac(pci_dev*pdev,uint8_t mac[ETH_ALEN]){
	uint8_t bus=pdev->bus?pdev->bus->number:0;
	mac[0]=0x02;
	mac[1]=0x80;
	mac[2]=0x86;
	mac[3]=(uint8_t)(pdev->device>>8);
	mac[4]=(uint8_t)pdev->device;
	mac[5]=bus^pdev->devfn;
}

int e1000e_probe(pci_dev*pdev,const struct pci_device_id*id){
	e1000e_priv*priv=NULL;
	net_device*netdev=NULL;
	unsigned irq_flags=PCI_IRQ_LEGACY;
	int count,r;
	if(unlikely(!pdev||!id))RET(EINVAL);
	if(unlikely(!irq_is_ready()))RET(EPROBE_DEFER);
	if((id->driver_data&E1000E_ID_FAMILY_MASK)>E1000E_PCH_PTP)
		RET(ENODEV);
	if(unlikely(!(priv=zalloc(sizeof(*priv)))))RET(ENOMEM);
	priv->pdev=pdev;
	priv->irq=-1;
	priv->info=e1000e_info_for_family((e1000e_mac_family)(id->driver_data&E1000E_ID_FAMILY_MASK));
	if(!priv->info){
		r=ENODEV;
		goto fail;
	}
	priv->quirks=priv->info->flags;
	if(id->driver_data&E1000E_ID_SERDES)priv->quirks|=E1000E_INFO_SERDES;
	priv->dma_dev=e1000e_dma_device(pdev);
	spinlock_init(&priv->state_lock);
	priv->rx_wait=(wait_queue)wait_queue_initiator("e1000e-rx");
	priv->state_wait=(wait_queue)wait_queue_initiator("e1000e-state");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if(!(pdev->resource[0].flags&PCI_RESOURCE_MEM)||pci_resource_len(pdev,0)<E1000E_MMIO_MIN_SIZE){
		r=ENODEV;
		goto disable;
	}
	priv->hw_addr=pci_iomap(pdev,0);
	if(!priv->hw_addr){
		r=ENODEV;
		goto disable;
	}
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
	if(count!=1){
		r=count?:ENOSPC;
		goto dma;
	}
	priv->vectors_allocated=true;
	if((r=pci_irq_vector(pdev,0))<0){
		r=-r;
		goto vectors;
	}
	priv->irq=(unsigned)r;
	netdev=netdev_alloc(sizeof(e1000e_priv*),"eth%d",&e1000e_netdev_ops);
	if(unlikely(!netdev)){
		r=ENOMEM;
		goto vectors;
	}
	*(e1000e_priv**)netdev_priv(netdev)=priv;
	priv->netdev=netdev;
	netdev->parent=priv->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=ETH_DATA_LEN;
	netdev->tx_queue_len=E1000E_TX_RING_SIZE-1U;
	if((r=netdev_set_address(netdev,priv->mac,ETH_ALEN))!=0)goto netdev;
	if((r=netdev_register(netdev))!=0)goto netdev;
	pci_set_drvdata(pdev,priv);
	priv->rx_worker=task_create_kernel_ex(
		"e1000e-rx",e1000e_rx_worker,priv,TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!priv->rx_worker)){
		r=errno?:ENOMEM;
		goto registered;
	}
	if((r=task_start(priv->rx_worker))!=0){
		task_free(priv->rx_worker);
		priv->rx_worker=NULL;
		goto registered;
	}
	if((r=netdev_set_up(netdev,true))!=0)goto worker;
	log_info(
		"%s: Intel %s at BAR0=%p irq %d (%s), %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,priv->info->name,priv->hw_addr,priv->irq,
		pdev->irq_mode==PCI_IRQ_MSIX?"MSI-X":pdev->irq_mode==PCI_IRQ_MSI?"MSI":"INTx",
		priv->mac[0],priv->mac[1],priv->mac[2],priv->mac[3],priv->mac[4],priv->mac[5]
	);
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
	{
		bool dma_safe=false;
		int qr=e1000e_quiesce_dma(priv,&dma_safe);
		if(qr||!dma_safe){
			log_error("%s: retaining failed-probe DMA ownership",pdev->name);
			pci_set_drvdata(pdev,priv);
			return 0;
		}
		e1000e_free_dma(priv);
		if(!r)r=qr;
	}
disable:
	e1000e_hw_stop(priv);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(priv);
	return r;
}

int e1000e_pci_quiesce(pci_dev*pdev){
	e1000e_priv*priv=pci_get_drvdata(pdev);
	bool dma_safe=false;
	uint16_t command;
	int r;
	if(!priv)return 0;
	if(priv->netdev&&priv->netdev->registered&&(r=netdev_set_up(priv->netdev,false))!=0)return r;
	if(priv->rx_ring||priv->tx_ring||priv->rx_buffers||priv->tx_buffers){
		r=e1000e_quiesce_dma(priv,&dma_safe);
		if(r||!dma_safe)return r?:EBUSY;
		e1000e_free_dma(priv);
		return 0;
	}
	pci_clear_master(pdev);
	CHKRET(pci_read_config_word(pdev,PCI_COMMAND,&command));
	return command&PCI_COMMAND_MASTER?EBUSY:0;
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
	if(priv->vectors_allocated)pci_free_irq_vectors(pdev);
	WARN_ON(priv->rx_ring||priv->tx_ring||priv->rx_buffers||priv->tx_buffers);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(priv->netdev)netdev_put(priv->netdev);
	free(priv);
}
