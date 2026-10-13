/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * PCI NVMe driver registration and namespace discovery.
 */

#define TAG "nvme-pci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include"nvme.h"

static spinlock nvme_instance_lock=spinlock_initiator;
static unsigned nvme_next_instance;

static unsigned nvme_format_index(uint8_t format){
	return (format&0x0fU)|((format&0x60U)>>1U);
}

static int nvme_identify_namespace(nvme_controller*c,uint32_t id){
	nvme_command command={0};
	nvme_completion completion={0};
	command.opcode=NVME_ADMIN_IDENTIFY;
	command.nsid=nvme_le32(id);
	command.admin.cdw10=nvme_le32(NVME_IDENTIFY_NAMESPACE);
	command.prp1=nvme_le64(c->namespace_dma);
	memset(c->namespace_buffer,0,NVME_PAGE_SIZE);
	dma_sync_single_for_device(c->dma_device,c->namespace_dma,NVME_PAGE_SIZE,DMA_FROM_DEVICE);
	if(nvme_queue_command(&c->admin,&command,&completion)!=0)return EIO;
	dma_sync_single_for_cpu(c->dma_device,c->namespace_dma,NVME_PAGE_SIZE,DMA_FROM_DEVICE);
	return 0;
}

static int nvme_register_namespace(nvme_controller*c,uint32_t id){
	nvme_id_namespace*identify=c->namespace_buffer;
	nvme_namespace*n;
	nvme_lbaf*format;
	uint64_t native_blocks;
	uint64_t sectors;
	unsigned index;
	uint32_t block_size;
	int r;
	if((r=nvme_identify_namespace(c,id))!=0)return r;
	if(!nvme_le64(identify->namespace_size))return ENODEV;
	index=nvme_format_index(identify->format);
	if(index>identify->format_count||index>=64U)return EINVAL;
	format=&identify->formats[index];
	if(format->data_shift<9U||format->data_shift>16U)return ENOTSUP;
	if(nvme_le16(format->metadata_size))return ENOTSUP;
	block_size=1U<<format->data_shift;
	native_blocks=nvme_le64(identify->namespace_size);
	if(native_blocks>UINT64_MAX/block_size)return EOVERFLOW;
	sectors=(native_blocks*block_size)/BLOCK_SECTOR_SIZE;
	if(!sectors)return ENODEV;
	if(c->namespace_count>=NVME_MAX_NAMESPACES)return ENOSPC;
	if(!(n=zalloc(sizeof(*n))))return ENOMEM;
	n->controller=c,n->id=id,n->native_blocks=native_blocks,n->block_size=block_size;
	blk_queue_init(&n->queue);
	if(snprintf(n->disk.name,sizeof(n->disk.name),"nvme%un%u",c->instance,id)<=0){
		free(n);
		return EINVAL;
	}
	n->disk.dev=makedev(NVME_MAJOR,c->instance*NVME_MAX_NAMESPACES+id);
	n->disk.capacity=sectors;
	n->disk.logical_block_size=block_size;
	n->disk.read_only=!!(identify->namespace_attributes&BIT(0));
	n->disk.queue=&n->queue;
	n->disk.ops=&nvme_block_ops;
	n->disk.private=n;
	if((r=add_disk(&n->disk))!=0){
		free(n);
		return r;
	}
	c->namespaces[c->namespace_count++]=n;
	log_info("%s: namespace %u, %"FMT_U64" sectors, logical block %u",n->disk.name,id,sectors,block_size);
	return 0;
}

static int nvme_probe(pci_dev*pdev,const struct pci_device_id*id){
	nvme_controller*c;
	int r;
	(void)id;
	if(unlikely(!pdev||pci_resource_len(pdev,0)<NVME_REG_DBS+4096U))return ENODEV;
	if(unlikely(!(c=zalloc(sizeof(*c)))))return ENOMEM;
	c->pci=pdev,c->dma_device=pci_dma_device(pdev);
	spinlock_lock(&nvme_instance_lock);
	c->instance=nvme_next_instance++;
	spinlock_unlock(&nvme_instance_lock);
	mutex_init(&c->controller_lock,"nvme-controller");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	pci_set_master(pdev);
	if(!(c->bar=pci_iomap(pdev,0))){
		r=EFAULT;
		goto disable;
	}
	if((r=nvme_controller_start(c))!=0)goto disable;
	for(uint32_t nsid=1;nsid<=c->namespace_total&&nsid<=NVME_MAX_NAMESPACES;nsid++){
		r=nvme_register_namespace(c,nsid);
		if(r&&r!=ENODEV)log_warn("%s namespace %u failed: %s",pdev->name,nsid,strerror(r));
	}
	if(!c->namespace_count){
		r=ENODEV;
		goto disable;
	}
	pci_set_drvdata(pdev,c);
	log_info("%s: NVMe controller with %u namespace%s",pdev->name,c->namespace_count,c->namespace_count==1?"":"s");
	return 0;
disable:
	(void)nvme_controller_stop(c);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(c);
	return r;
}

static int nvme_quiesce(pci_dev*pdev){
	nvme_controller*c=pci_get_drvdata(pdev);
	if(!c)return 0;
	return nvme_controller_quiesce(c);
}

static void nvme_remove(pci_dev*pdev){
	nvme_controller*c=pci_get_drvdata(pdev);
	int r;
	if(!c)return;
	if((r=nvme_controller_stop(c))!=0){
		log_error("%s: NVMe remove after quiesce failed: %s",pdev->name,strerror(r));
		return;
	}
	pci_set_drvdata(pdev,NULL);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	free(c);
}

static const struct pci_device_id nvme_ids[]={
	{
		.vendor=PCI_ANY_ID,
		.device=PCI_ANY_ID,
		.subvendor=PCI_ANY_ID,
		.subdevice=PCI_ANY_ID,
		.class=NVME_PCI_CLASS,
		.class_mask=0xffffffU,
	},
	{},
};

static pci_driver nvme_driver={
	.name="nvme",
	.id_table=nvme_ids,
	.probe=nvme_probe,
	.quiesce=nvme_quiesce,
	.remove=nvme_remove,
};

REGISTER_PCI_DRIVER(nvme_driver);
