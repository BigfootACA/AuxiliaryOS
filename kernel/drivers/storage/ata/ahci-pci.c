/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI AHCI controller driver
 */

#define TAG "ahci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/pci/pci.h>
#include<kernel/storage/scsi.h>
#include<platform.h>
#include"ahci-internal.h"

#define PCI_CLASS_STORAGE_SATA_AHCI 0x010601

static int hba_wait_clear(ahci_hba*h,unsigned reg,uint32_t mask,unsigned timeout){
	uint64_t deadline=timer_read_milliseconds()+timeout;
	unsigned spins=10000000;
	while(mmio_read32(h->mmio+reg)&mask){
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!--spins)RET(ETIMEDOUT);
		cpu_relax();
	}
	return 0;
}

static int hba_reset(ahci_hba*h){
	uint32_t value;
	if(mmio_read32(h->mmio+AHCI_CAP2)&AHCI_CAP2_BOH){
		value=mmio_read32(h->mmio+AHCI_BOHC)|AHCI_BOHC_OOS;
		mmio_write32(h->mmio+AHCI_BOHC,value);
		CHKRET(hba_wait_clear(h,AHCI_BOHC,AHCI_BOHC_BOS|AHCI_BOHC_BB,2000));
	}
	value=mmio_read32(h->mmio+AHCI_GHC)|AHCI_GHC_AE|AHCI_GHC_HR;
	mmio_write32(h->mmio+AHCI_GHC,value);
	CHKRET(hba_wait_clear(h,AHCI_GHC,AHCI_GHC_HR,1000));
	mmio_write32(h->mmio+AHCI_GHC,mmio_read32(h->mmio+AHCI_GHC)|AHCI_GHC_AE);
	return 0;
}

static const scsi_host_template ahci_template={
	.name="ahci",
	.queuecommand=ahci_scsi_queue,
};

/*
 * Without an interrupt, commands poll PxCI instead. The interrupt controller
 * comes up before any PCI host, and nothing rebinds PCI devices when one
 * appears later, so deferring the probe here would lose the disk for good.
 */
static int ahci_register_irq(ahci_hba*h){
	int count,r;
	if(!h||!h->pdev||!h->mmio)return EINVAL;
	h->polling=true;
	if(!irq_is_ready())return 0;
	count=pci_alloc_irq_vectors(h->pdev,1,1,PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1)return 0;
	h->vectors_allocated=true;
	if((r=pci_irq_vector(h->pdev,0))<0){
		pci_free_irq_vectors(h->pdev);
		h->vectors_allocated=false;
		return 0;
	}
	h->irq=(unsigned)r;
	if((r=irq_register(h->irq,ahci_hba_irq,h,"ahci"))!=0){
		pci_free_irq_vectors(h->pdev);
		h->vectors_allocated=false;
		return 0;
	}
	h->irq_registered=true;
	h->polling=false;
	mmio_write32(h->mmio+AHCI_GHC,
		mmio_read32(h->mmio+AHCI_GHC)|AHCI_GHC_IE);
	irq_enable(h->irq);
	return 0;
}

static void ahci_unregister_irq(ahci_hba*h){
	if(!h)return;
	if(h->mmio)mmio_write32(h->mmio+AHCI_GHC,
		mmio_read32(h->mmio+AHCI_GHC)&~AHCI_GHC_IE);
	if(h->irq_registered){
		irq_disable(h->irq);
		(void)irq_unregister_handler(h->irq,ahci_hba_irq,h);
		h->irq_registered=false;
	}
	if(h->vectors_allocated&&h->pdev){
		pci_free_irq_vectors(h->pdev);
		h->vectors_allocated=false;
	}
}

static int destroy_ports(ahci_hba*h){
	int r;
	for(unsigned i=0;i<AHCI_MAX_PORTS;i++)
		if((r=ahci_port_destroy(&h->ports[i]))!=0)return r;
	return 0;
}

// the HBA, once its SCSI host is gone
static void ahci_hba_release(void*argument){
	free(argument);
}

static int ahci_probe_cleanup(pci_dev*pdev,ahci_hba*h,int probe_error){
	int r;
	if((r=ahci_hba_quiesce(h))!=0){
		pci_set_drvdata(pdev,h);
		return r;
	}
	if(h->host)scsi_host_free(h->host);
	pci_set_drvdata(pdev,NULL);
	pci_disable_device(pdev);
	free(h);
	return probe_error;
}

static int ahci_probe(pci_dev*pdev,const struct pci_device_id*id){
	ahci_hba*h;
	unsigned online=0;
	int r;
	(void)id;
	if(unlikely(!pdev||pdev->resource[5].size<AHCI_PORT_BASE))RET(ENODEV);
	if(unlikely(!(h=zalloc(sizeof(*h)))))RET(ENOMEM);
	h->pdev=pdev,h->dma_dev=pci_dma_device(pdev),h->mmio_size=pci_resource_len(pdev,5);
	if(unlikely(!h->dma_dev)){r=ENODEV;goto fail;}
	if(unlikely((r=pci_enable_device(pdev))!=0))goto fail;
	pci_clear_master(pdev);
	if(unlikely(!(h->mmio=pci_iomap(pdev,5)))){
		r=EFAULT;
		goto disable;
	}
	if(unlikely((r=hba_reset(h))!=0))goto disable;
	h->capabilities=mmio_read32(h->mmio+AHCI_CAP);
	h->ports_implemented=mmio_read32(h->mmio+AHCI_PI);
	h->slots=((h->capabilities>>8)&0x1f)+1;
	h->supports_64bit=!!(h->capabilities&AHCI_CAP_S64A);
	if(unlikely(!(h->host=scsi_host_alloc(&ahci_template,0)))){
		r=ENOMEM;
		goto disable;
	}
	h->host->hostdata=h,h->host->max_id=AHCI_MAX_PORTS,h->host->max_lun=1;
	h->host->max_sectors=AHCI_BOUNCE_SIZE/BLOCK_SECTOR_SIZE;
	pci_set_drvdata(pdev,h);
	pci_set_master(pdev);
	if((r=ahci_register_irq(h))!=0)goto ports;
	if(h->polling)log_warn("%s: no interrupt, polling commands",pdev->name);
	for(unsigned i=0;i<AHCI_MAX_PORTS;i++){
		ahci_port*p=&h->ports[i];
		if(!(h->ports_implemented&BIT(i)))continue;
		if((uint64_t)AHCI_PORT_BASE+(uint64_t)(i+1)*AHCI_PORT_SIZE>h->mmio_size)continue;
		p->hba=h,p->number=i,p->implemented=true;
		p->regs=h->mmio+AHCI_PORT_BASE+i*AHCI_PORT_SIZE;
		r=ahci_port_init(p);
		if(!r)online++;
		else if(r==ENODEV)log_debug(
			"%s port %u has no ATA disk (SSTS %08x SIG %08x)",
			pdev->name,i,mmio_read32(p->regs+AHCI_P_SSTS),mmio_read32(p->regs+AHCI_P_SIG)
		);
		else{
			log_warn("%s port %u initialization failed: %s",pdev->name,i,strerror(r));
		}
	}
	if(unlikely(!online)){
		r=ENODEV;
		goto ports;
	}
	if(unlikely((r=scsi_add_host(h->host,NULL))!=0))goto ports;
	if((r=scsi_scan_host(h->host))!=0)
		log_warn("%s SCSI scan completed with error: %s",pdev->name,strerror(r));
	if(unlikely(!h->host->device_count)){
		r=ENODEV;
		goto ports;
	}
	log_info("%s: AHCI, %u command slots, %u active ports%s",pdev->name,h->slots,online,h->supports_64bit?", 64-bit DMA":"");
	return 0;
ports:
	return ahci_probe_cleanup(pdev,h,r);
disable:
	pci_clear_master(pdev),pci_disable_device(pdev);
fail:
	pci_set_drvdata(pdev,NULL);
	free(h);
	return r;
}

static void ahci_remove(pci_dev*pdev){
	ahci_hba*h=pci_get_drvdata(pdev);
	int r,remove_result;
	if(unlikely(!h))return;
	remove_result=scsi_remove_host(h->host);
	pci_clear_master(pdev);
	if((r=destroy_ports(h))!=0){
		log_warn("AHCI DMA teardown deferred: %s",strerror(r));
		return;
	}
	ahci_unregister_irq(h);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
	if(!remove_result){
		scsi_host_free(h->host);
		free(h);
		return;
	}
	/* PCI remove is infallible. Keep the detached host alive until old block
	* file references close, then finish the retryable SCSI teardown. */
	if(remove_result==EBUSY&&!(r=scsi_remove_host_later(h->host,ahci_hba_release,h)))return;
	log_warn("AHCI SCSI host retained after remove: %s",strerror(remove_result));
}

int ahci_hba_quiesce(ahci_hba*h){
	int r;
	if(!h)return 0;
	if(h->host&&h->host->registered){
		/* scsi_remove_host() takes disks offline even when it says EBUSY, which only suits hardware that is gone. */
		if(h->host->online&&scsi_host_busy(h->host))return EBUSY;
		r=scsi_remove_host(h->host);
		if(r)return r;
	}
	for(unsigned i=0;i<AHCI_MAX_PORTS;i++)
		if((r=ahci_port_quiesce(&h->ports[i]))!=0)return r;
	if(h->pdev)pci_clear_master(h->pdev);
	if((r=destroy_ports(h))!=0)return r;
	ahci_unregister_irq(h);
	return 0;
}

static int ahci_quiesce(pci_dev*pdev){
	ahci_hba*h=pci_get_drvdata(pdev);
	return ahci_hba_quiesce(h);
}

static const struct pci_device_id ahci_ids[]={
	{
		.vendor=PCI_ANY_ID,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.class=PCI_CLASS_STORAGE_SATA_AHCI,
		.class_mask=0xffffff,
	},
	{},
};

static pci_driver ahci_driver={
	.name="ahci",
	.id_table=ahci_ids,
	.probe=ahci_probe,
	.quiesce=ahci_quiesce,
	.remove=ahci_remove,
};

REGISTER_PCI_DRIVER(ahci_driver);
