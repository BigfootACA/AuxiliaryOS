#include "vmxnet3-main-private.h"

int vmxnet3_probe(pci_dev*pdev,const struct pci_device_id*id){
	vmxnet3_adapter*a=NULL;
	net_device*netdev=NULL;
	uint8_t mac[ETH_ALEN];
	uint32_t versions;
	int count,r;
	if(unlikely(!pdev||!id||!irq_is_ready()))RET(EPROBE_DEFER);
	if(unlikely(id->vendor!=VMXNET3_VENDOR_ID||id->device!=VMXNET3_DEVICE_ID))
		RET(ENODEV);
	if(unlikely(!(a=zalloc(sizeof(*a)))))RET(ENOMEM);
	a->pdev=pdev;
	a->irq=-1;
	spinlock_init(&a->ring_lock);
	spinlock_init(&a->command_lock);
	a->worker_wait=(wait_queue)wait_queue_initiator("vmxnet3-worker");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_clear_master(pdev);
	if(
		!(pdev->resource[VMXNET3_BAR0].flags&PCI_RESOURCE_MEM)||
		!(pdev->resource[VMXNET3_BAR1].flags&PCI_RESOURCE_MEM)||
		pci_resource_len(pdev,VMXNET3_BAR0)<VMXNET3_BAR0_SIZE||
		pci_resource_len(pdev,VMXNET3_BAR1)<VMXNET3_BAR1_SIZE||
		!(a->bar0=pci_iomap(pdev,VMXNET3_BAR0))||
		!(a->bar1=pci_iomap(pdev,VMXNET3_BAR1))
	){
		r=ENODEV;
		goto disable;
	}
	a->dma_dev=pci_dma_device(pdev);
	versions=vmxnet3_read1(a,VMXNET3_REG_VRRS);
	if(!(versions&VMXNET3_REVISION_1)){
		r=ENOTSUP;
		goto disable;
	}
	vmxnet3_write1(a,VMXNET3_REG_VRRS,VMXNET3_REVISION_1);
	a->revision=1;
	versions=vmxnet3_read1(a,VMXNET3_REG_UVRS);
	if(!(versions&VMXNET3_UPT_VERSION_1)){
		r=ENOTSUP;
		goto disable;
	}
	vmxnet3_write1(a,VMXNET3_REG_UVRS,VMXNET3_UPT_VERSION_1);
	if((r=vmxnet3_read_perm_mac(a,mac))!=0)goto disable;
	pci_set_master(pdev);
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){
		r=count?:ENOSPC;
		goto disable;
	}
	a->vectors_allocated=true;
	if((r=pci_irq_vector(pdev,0))<0){
		r=-r;
		goto vectors;
	}
	a->irq=(unsigned)r;
	netdev=netdev_alloc(sizeof(vmxnet3_adapter*),"eth%d",&vmxnet3_netdev_ops);
	if(!netdev){
		r=ENOMEM;
		goto vectors;
	}
	*(vmxnet3_adapter**)netdev_priv(netdev)=a;
	netdev->parent=a->dma_dev;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=ETH_DATA_LEN;
	netdev->tx_queue_len=VMXNET3_RING_SIZE-1;
	a->netdev=netdev;
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0||(r=netdev_register(netdev))!=0)goto netdev_fail;
	pci_set_drvdata(pdev,a);
	(void)netdev_set_carrier(netdev,false);
	if((r=netdev_set_up(netdev,true))!=0)goto registered;
	log_info(
		"%s: VMware vmxnet3 rev %u BAR0=%p BAR1=%p irq %d (%s), %02x:%02x:%02x:%02x:%02x:%02x",
		netdev->name,a->revision,a->bar0,a->bar1,a->irq,vmxnet3_irq_mode(pdev),mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]
	);
	return 0;
registered:
	if(a->shared){
		log_error("%s: retaining failed-open DMA ownership",pdev->name);
		return 0;
	}
	pci_set_drvdata(pdev,NULL);
	(void)netdev_unregister(netdev);
netdev_fail:
	a->netdev=NULL;
	netdev_put(netdev);
vectors:
	pci_free_irq_vectors(pdev);
	a->vectors_allocated=false;
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(a);
	return r;
}

int vmxnet3_pci_quiesce(pci_dev*pdev){
	vmxnet3_adapter*a=pci_get_drvdata(pdev);
	int r;
	if(!a)return 0;
	if(
		a->netdev&&a->netdev->registered&&
		(r=netdev_set_up(a->netdev,false))!=0
	)return r;
	if(a->shared){
		if((r=vmxnet3_quiesce_commands(a,true))!=0)return r;
		if((r=vmxnet3_disable_bus_master(a))!=0)return r;
		vmxnet3_free_dma(a);
		return 0;
	}
	return vmxnet3_disable_bus_master(a);
}

void vmxnet3_remove(pci_dev*pdev){
	vmxnet3_adapter*a=pci_get_drvdata(pdev);
	if(!a)return;
	__atomic_store_n(&a->removing,true,__ATOMIC_RELEASE);
	if(a->netdev&&a->netdev->registered)(void)netdev_unregister(a->netdev);
	while(__atomic_load_n(&a->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(a->irq_registered){
		(void)irq_unregister_handler(a->irq,vmxnet3_interrupt,a);
		a->irq_registered=false;
	}
	if(a->worker){
		uintn_t flags=spinlock_lock_irqsave(&a->ring_lock);
		a->worker_stopping=true;
		wait_queue_wake_all(&a->worker_wait);
		spinlock_unlock_irqrestore(&a->ring_lock,flags);
		(void)task_join(a->worker,NULL);
		a->worker=NULL;
	}
	WARN_ON(a->shared||a->queues||a->tx_ring||a->rx_ring[0]);
	if(a->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(a->netdev)netdev_put(a->netdev);
	free(a);
}
