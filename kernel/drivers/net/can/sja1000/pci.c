/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * QEMU SJA1000-compatible PCI boards: Kvaser, MIOe-3680 and PCM-3680i.
 */

#define TAG "sja1000-pci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/pci/pci.h>
#include "core.h"

#define KVASER_VENDOR 0x10e8U
#define KVASER_DEVICE 0x8406U
#define KVASER_VENDOR2 0x1a07U
#define KVASER_DEVICE2 0x0008U
#define MIOE3680_VENDOR 0x13feU
#define MIOE3680_DEVICE 0xc302U
#define PCM3680_VENDOR 0x13feU
#define PCM3680_DEVICE 0xc002U
#define SJA_PCI_MAX_CHANNELS 2U
#define KVASER_S5920_INTCSR 0x38U
#define KVASER_S5920_ADDON_IRQ_ENABLE 0x2000U

typedef struct sja_pci_card{
	pci_dev*pdev;
	net_device*netdev[SJA_PCI_MAX_CHANNELS];
	unsigned channels;
	unsigned irq;
	bool vectors_allocated;
}sja_pci_card;

static void kvaser_irq_gate(sja1000_priv*priv,bool enable){
	uint8_t*reg;
	uint32_t value;
	if(!priv||!priv->irq_gate_data)return;
	reg=(uint8_t*)priv->irq_gate_data+KVASER_S5920_INTCSR;
	value=mmio_read32(reg);
	if(enable)value|=KVASER_S5920_ADDON_IRQ_ENABLE;
	else value&=~KVASER_S5920_ADDON_IRQ_ENABLE;
	mmio_write32(reg,value);
}

static const struct pci_device_id sja_pci_ids[]={
	{.vendor=KVASER_VENDOR,.device=KVASER_DEVICE,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=KVASER_VENDOR2,.device=KVASER_DEVICE2,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=MIOE3680_VENDOR,.device=MIOE3680_DEVICE,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{.vendor=PCM3680_VENDOR,.device=PCM3680_DEVICE,.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static bool sja_is_kvaser(const pci_dev*pdev){
	return pdev&&((pdev->vendor==KVASER_VENDOR&&pdev->device==KVASER_DEVICE)||
		(pdev->vendor==KVASER_VENDOR2&&pdev->device==KVASER_DEVICE2));
}

static bool sja_bar_present(pci_dev*pdev,unsigned bar,uint64_t minimum){
	return (pdev->resource[bar].flags&(PCI_RESOURCE_IO|PCI_RESOURCE_MEM))&&
		pci_resource_len(pdev,bar)>=minimum;
}

static int sja_card_register_channel(
	sja_pci_card*card,unsigned channel,void*io,unsigned stride,
	unsigned irq,sja1000_irq_gate gate,void*gate_data
){
	net_device*dev;
	sja1000_priv*priv;
	int r;
	dev=netdev_alloc(sizeof(sja1000_priv),"can%d",&sja1000_netdev_ops);
	if(!dev)RET(ENOMEM);
	dev->parent=pci_dma_device(card->pdev);
	if((r=sja1000_attach(
		dev,card->pdev,io,stride,irq,card->pdev->irq_mode,gate
	))!=0){
		netdev_put(dev);
		return r;
	}
	priv=netdev_priv(dev);
	priv->irq_gate_data=gate_data;
	if((r=netdev_register(dev))!=0){
		netdev_put(dev);
		return r;
	}
	card->netdev[channel]=dev;
	if((r=netdev_set_up(dev,true))!=0){
		card->netdev[channel]=NULL;
		(void)netdev_unregister(dev);
		netdev_put(dev);
		return r;
	}
	return 0;
}

static int sja_pci_probe(pci_dev*pdev,const struct pci_device_id*id){
	sja_pci_card*card;
	void*io0=NULL,*io1=NULL,*gate=NULL;
	unsigned channels,stride;
	int count,irq,r;
	if(!pdev||!id||!irq_is_ready())RET(EPROBE_DEFER);
	if((r=pci_enable_device(pdev))!=0)return r;
	if(sja_is_kvaser(pdev)){
		if(!sja_bar_present(pdev,1,0x20)||!sja_bar_present(pdev,0,0x40)){
			r=ENODEV;
			goto disable;
		}
		channels=1;
		stride=1;
		if(!(io0=pci_iomap(pdev,1))||!(gate=pci_iomap(pdev,0))){
			r=EFAULT;
			goto disable;
		}
	}else{
		if(!sja_bar_present(pdev,0,0x20)||!sja_bar_present(pdev,1,0x20)){
			r=ENODEV;
			goto disable;
		}
		channels=2;
		stride=id->device==MIOE3680_DEVICE?4:1;
		if(!(io0=pci_iomap(pdev,0))||!(io1=pci_iomap(pdev,1))){
			r=EFAULT;
			goto disable;
		}
	}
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
	irq=(unsigned)r;
	if(!(card=zalloc(sizeof(*card)))){
		pci_free_irq_vectors(pdev);
		r=ENOMEM;
		goto disable;
	}
	card->pdev=pdev;
	card->channels=channels;
	card->irq=irq;
	card->vectors_allocated=true;
	if((r=sja_card_register_channel(
		card,0,io0,stride,irq,sja_is_kvaser(pdev)?kvaser_irq_gate:NULL,
		gate
	))!=0)goto fail_card;
	if(channels==2&&(r=sja_card_register_channel(card,1,io1,stride,irq,NULL,NULL))!=0)
		goto fail_card;
	pci_set_drvdata(pdev,card);
	log_info("%s: SJA1000 CAN PCI controller with %u channel%s",pdev->name,
		channels,channels==1?"":"s");
	return 0;
fail_card:
	for(unsigned i=0;i<channels;i++)if(card->netdev[i]){
		(void)netdev_set_up(card->netdev[i],false);
		(void)netdev_unregister(card->netdev[i]);
		netdev_put(card->netdev[i]);
	}
	pci_free_irq_vectors(pdev);
	free(card);
disable:
	pci_disable_device(pdev);
	return r;
}

static int sja_pci_quiesce(pci_dev*pdev){
	sja_pci_card*card=pci_get_drvdata(pdev);
	if(!card)return 0;
	for(unsigned i=0;i<card->channels;i++)if(
		card->netdev[i]&&card->netdev[i]->registered
	){
		int r=netdev_unregister(card->netdev[i]);
		if(r)return r;
	}
	return 0;
}

static void sja_pci_remove(pci_dev*pdev){
	sja_pci_card*card=pci_get_drvdata(pdev);
	if(!card)return;
	(void)sja_pci_quiesce(pdev);
	for(unsigned i=0;i<card->channels;i++)if(card->netdev[i]){
		netdev_put(card->netdev[i]);
	}
	if(card->vectors_allocated)pci_free_irq_vectors(pdev);
	pci_set_drvdata(pdev,NULL);
	free(card);
	pci_disable_device(pdev);
}

static pci_driver sja_pci_driver={
	.name="sja1000-pci",
	.id_table=sja_pci_ids,
	.probe=sja_pci_probe,
	.quiesce=sja_pci_quiesce,
	.remove=sja_pci_remove,
};

REGISTER_PCI_DRIVER(sja_pci_driver);
