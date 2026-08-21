/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "ctucanfd-pci"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdlib.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include "core.h"

#define CTU_VENDOR 0x1760U
#define CTU_DEVICE 0xff00U
#define CTU_ID_CORES_MASK 0x0fU
#define CTU_BAR0_SIZE 0x8000U
#define CTU_BAR1_SIZE 0x10000U
#define CTU_CRA_OFFSET 0x4000U
#define CTU_CRA_A2P_IE 0x50U
#define CTU_CORE_STRIDE 0x4000U
#define CTU_MAX_CORES 2U

typedef struct ctu_card{
	pci_dev*pdev;
	net_device*netdev[CTU_MAX_CORES];
	uint8_t*cra;
	unsigned cores;
	bool vectors_allocated;
	bool irq_gate_enabled;
}ctu_card;

static const struct pci_device_id ctu_ids[]={
	{.vendor=CTU_VENDOR,.device=CTU_DEVICE,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static int ctu_probe(pci_dev*pdev,const struct pci_device_id*id){
	ctu_card*card;
	void*bar0,*bar1;
	unsigned cores;
	int count,irq,r;
	(void)id;
	if(!pdev||!irq_is_ready())RET(EPROBE_DEFER);
	if((r=pci_enable_device(pdev))!=0)return r;
	pci_set_master(pdev);
	if(pci_resource_len(pdev,0)<CTU_BAR0_SIZE||pci_resource_len(pdev,1)<CTU_BAR1_SIZE){
		r=ENODEV;
		goto disable;
	}
	if(!(bar0=pci_iomap(pdev,0))||!(bar1=pci_iomap(pdev,1))){
		r=EFAULT;
		goto disable;
	}
	cores=mmio_read32((uint8_t*)bar0+CTU_DEVICE_ID)&CTU_ID_CORES_MASK;
	if(!cores||cores>CTU_MAX_CORES)cores=CTU_MAX_CORES;
	count=pci_alloc_irq_vectors(pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1){
		r=count<0?-count:ENOSPC;
		goto disable;
	}
	if((r=pci_irq_vector(pdev,0))<0){
		r=-r;
		pci_free_irq_vectors(pdev);
		goto disable;
	}
	if(!(card=zalloc(sizeof(*card)))){
		pci_free_irq_vectors(pdev);
		r=ENOMEM;
		goto disable;
	}
	card->pdev=pdev;
	card->cores=cores;
	card->cra=(uint8_t*)bar0+CTU_CRA_OFFSET;
	card->vectors_allocated=true;
	irq=(unsigned)r;
	for(unsigned i=0;i<cores;i++){
		net_device*dev=netdev_alloc(sizeof(ctucan_priv),"can%d",&ctucan_netdev_ops);
		if(!dev){r=ENOMEM;goto fail;}
		dev->parent=pci_dma_device(pdev);
		if((r=ctucan_attach(
			dev,pdev,(uint8_t*)bar1+i*CTU_CORE_STRIDE,irq,pdev->irq_mode
		))!=0){
			netdev_put(dev);
			goto fail;
		}
		if((r=netdev_register(dev))!=0){
			netdev_put(dev);
			goto fail;
		}
		card->netdev[i]=dev;
		if((r=netdev_set_up(dev,true))!=0)goto fail;
	}
	mmio_write32(card->cra+CTU_CRA_A2P_IE,1);
	card->irq_gate_enabled=true;
	pci_set_drvdata(pdev,card);
	log_info("%s: CTU CAN FD with %u core%s",pdev->name,cores,cores==1?"":"s");
	return 0;
fail:
	for(unsigned i=0;i<cores;i++)if(card->netdev[i]){
		(void)netdev_set_up(card->netdev[i],false);
		(void)netdev_unregister(card->netdev[i]);
		netdev_put(card->netdev[i]);
	}
	pci_free_irq_vectors(pdev);
	free(card);
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	return r;
}

static int ctu_quiesce(pci_dev*pdev){
	ctu_card*card=pci_get_drvdata(pdev);
	if(!card)return 0;
	for(unsigned i=0;i<card->cores;i++)if(card->netdev[i]&&card->netdev[i]->registered){
		int r=netdev_unregister(card->netdev[i]);
		if(r)return r;
	}
	if(card->irq_gate_enabled){
		mmio_write32(card->cra+CTU_CRA_A2P_IE,0);
		card->irq_gate_enabled=false;
	}
	pci_clear_master(pdev);
	return 0;
}

static void ctu_remove(pci_dev*pdev){
	ctu_card*card=pci_get_drvdata(pdev);
	if(!card)return;
	(void)ctu_quiesce(pdev);
	for(unsigned i=0;i<card->cores;i++)if(card->netdev[i]){
		netdev_put(card->netdev[i]);
	}
	if(card->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_set_drvdata(pdev,NULL);
	free(card);
	pci_disable_device(pdev);
}

static pci_driver ctu_driver={
	.name="ctucanfd-pci",
	.id_table=ctu_ids,
	.probe=ctu_probe,
	.quiesce=ctu_quiesce,
	.remove=ctu_remove,
};

REGISTER_PCI_DRIVER(ctu_driver);
