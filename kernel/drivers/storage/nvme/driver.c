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
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include"nvme.h"

static spinlock nvme_instance_lock=spinlock_initiator;
static unsigned nvme_next_instance;

static int nvme_register_irq(nvme_controller*c){
	int count,r;
	if(!c||!c->pci||!c->bar)return EINVAL;
	if(!irq_is_ready())return EPROBE_DEFER;
	/* A pin stays asserted until its doorbell moves, which the handler does not do. */
	count=pci_alloc_irq_vectors(c->pci,1,1,PCI_IRQ_MSIX|PCI_IRQ_MSI);
	if(count!=1)return count<0?-count:ENOSPC;
	c->vectors_allocated=true;
	if((r=pci_irq_vector(c->pci,0))<0){
		pci_free_irq_vectors(c->pci);
		c->vectors_allocated=false;
		return -r;
	}
	c->irq=(unsigned)r;
	if((r=irq_register(c->irq,nvme_controller_irq,c,"nvme"))!=0){
		pci_free_irq_vectors(c->pci);
		c->vectors_allocated=false;
		return r;
	}
	c->irq_registered=true;
	mmio_write32(c->bar+NVME_REG_INTMS,0);
	irq_enable(c->irq);
	return 0;
}

static void nvme_unregister_irq(nvme_controller*c){
	if(!c)return;
	if(c->bar)mmio_write32(c->bar+NVME_REG_INTMS,UINT32_MAX);
	if(c->irq_registered){
		irq_disable(c->irq);
		(void)irq_unregister_handler(c->irq,nvme_controller_irq,c);
		c->irq_registered=false;
	}
	if(c->vectors_allocated&&c->pci){
		pci_free_irq_vectors(c->pci);
		c->vectors_allocated=false;
	}
}

int nvme_namespace_dev_number(unsigned instance,uint32_t namespace_id,dev_t*dev){
	uint64_t slot,minor;
	if(!dev||!namespace_id||namespace_id>NVME_MAX_NAMESPACES)return EINVAL;
	slot=(uint64_t)instance*NVME_MAX_NAMESPACES+(namespace_id-1U);
	minor=slot*BLOCK_MAX_PARTITIONS;
	if(minor>NVME_MINOR_LIMIT-(BLOCK_MAX_PARTITIONS-1U))return ENOSPC;
	*dev=makedev(NVME_MAJOR,(unsigned)minor);
	return 0;
}

static unsigned nvme_format_index(uint8_t format){
	return (format&0x0fU)|((format&0x60U)>>1U);
}

static bool nvme_bytes_set(const uint8_t*data,size_t length){
	for(size_t i=0;i<length;i++)if(data[i])return true;
	return false;
}

static void nvme_hex(char*out,size_t size,const uint8_t*data,size_t length){
	static const char digits[]="0123456789abcdef";
	size_t used=0;
	for(size_t i=0;i<length&&used+2U<size;i++){
		out[used++]=digits[data[i]>>4];
		out[used++]=digits[data[i]&0x0fU];
	}
	out[used]=0;
}

static void nvme_uuid(char*out,size_t size,const uint8_t*u){
	snprintf(out,size,
		"uuid.%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		u[0],u[1],u[2],u[3],u[4],u[5],u[6],u[7],
		u[8],u[9],u[10],u[11],u[12],u[13],u[14],u[15]);
}

static void nvme_eui(char*out,size_t size,const uint8_t*data,size_t length){
	strlcpy(out,"eui.",size);
	nvme_hex(out+4,size-4,data,length);
}

void nvme_namespace_identity(
	blk_disk_identity*identity,const nvme_id_namespace*identify,
	const void*descriptors,size_t length
){
	const uint8_t*data=descriptors;
	if(!identity||!identify)return;
	memcpy(identity->namespace_nguid,identify->namespace_guid,16U);
	memcpy(identity->eui64,identify->eui64,8U);
	for(size_t offset=0;data&&offset+4U<=length;){
		uint8_t type=data[offset],size=data[offset+1U];
		const uint8_t*value=data+offset+4U;
		if(!size||offset+4U+size>length)break;
		if(type==1U&&size==8U)memcpy(identity->eui64,value,8U);
		else if(type==2U&&size==16U)memcpy(identity->namespace_nguid,value,16U);
		else if(type==3U&&size==16U)memcpy(identity->namespace_uuid,value,16U);
		offset+=4U+size;
	}
	if(nvme_bytes_set(identity->namespace_uuid,16U))
		nvme_uuid(identity->designator,sizeof(identity->designator),
			identity->namespace_uuid);
	else if(nvme_bytes_set(identity->namespace_nguid,16U))
		nvme_eui(identity->designator,sizeof(identity->designator),
			identity->namespace_nguid,16U);
	else if(nvme_bytes_set(identity->eui64,8U))
		nvme_eui(identity->designator,sizeof(identity->designator),
			identity->eui64,8U);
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

static int nvme_identify_namespace_descriptors(nvme_controller*c,uint32_t id){
	nvme_command command={0};
	nvme_completion completion={0};
	if(!c->data_buffer)return ENOMEM;
	command.opcode=NVME_ADMIN_IDENTIFY;
	command.nsid=nvme_le32(id);
	command.admin.cdw10=nvme_le32(NVME_IDENTIFY_NAMESPACE_DESCRIPTORS);
	command.prp1=nvme_le64(c->data_dma);
	memset(c->data_buffer,0,NVME_PAGE_SIZE);
	dma_sync_single_for_device(c->dma_device,c->data_dma,NVME_PAGE_SIZE,DMA_FROM_DEVICE);
	if(nvme_queue_command(&c->admin,&command,&completion)!=0)return EIO;
	dma_sync_single_for_cpu(c->dma_device,c->data_dma,NVME_PAGE_SIZE,DMA_FROM_DEVICE);
	return 0;
}

int nvme_namespace_read_identity(nvme_namespace*n,const nvme_id_namespace*identify,
	blk_disk_identity*identity
){
	nvme_controller*c=n?n->controller:NULL;
	int r;
	if(!c||!identify||!identity)return EINVAL;
	if((r=mutex_lock_uninterruptible(&c->controller_lock))!=0)return r;
	r=nvme_identify_namespace_descriptors(c,n->id);
	nvme_namespace_identity(identity,identify,r?NULL:c->data_buffer,r?0:NVME_PAGE_SIZE);
	mutex_unlock(&c->controller_lock);
	return r;
}

static int nvme_register_namespace(nvme_controller*c,uint32_t id){
	nvme_id_namespace*identify=c->namespace_buffer;
	nvme_namespace*n;
	nvme_lbaf*format;
	blk_disk_identity*identity;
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
	n->queue.limits.max_sectors=c->max_transfer/BLOCK_SECTOR_SIZE;
	if(snprintf(n->disk.name,sizeof(n->disk.name),"nvme%un%u",c->instance,id)<=0){
		free(n);
		return EINVAL;
	}
	if((r=nvme_namespace_dev_number(c->instance,id,&n->disk.dev))!=0){
		free(n);
		return r;
	}
	n->disk.capacity=sectors;
	n->disk.logical_block_size=block_size;
	n->disk.read_only=!!(identify->namespace_attributes&BIT(0));
	n->disk.queue=&n->queue;
	n->disk.ops=&nvme_block_ops;
	n->disk.private=n;
	n->disk.controller=c->pci?c->pci->dev:NULL;
	if(!(identity=blk_disk_identity_get(&n->disk))){
		free(n);
		return ENOMEM;
	}
	strlcpy(identity->bus,"nvme",sizeof(identity->bus));
	strlcpy(identity->serial,c->serial,sizeof(identity->serial));
	strlcpy(identity->model,c->model,sizeof(identity->model));
	strlcpy(identity->revision,c->firmware,sizeof(identity->revision));
	identity->namespace_id=id,identity->namespace_valid=true;
	(void)nvme_namespace_read_identity(n,identify,identity);
	if(c->pci){
		snprintf(identity->controller,sizeof(identity->controller),"pci-%s",c->pci->name);
		snprintf(identity->path,sizeof(identity->path),
			"pci-%s-nvme-%u",c->pci->name,id);
	}
	if((r=add_disk(&n->disk))!=0){
		blk_disk_identity_put(&n->disk);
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
	pci_set_drvdata(pdev,c);
	pci_set_master(pdev);
	if(!(c->bar=pci_iomap(pdev,0))){
		r=EFAULT;
		goto disable;
	}
	if((r=nvme_register_irq(c))!=0){
		if(r==EPROBE_DEFER)goto disable;
		c->polling=true;
		log_warn("%s: no interrupt, polling completions: %s",pdev->name,strerror(r));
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
	{
		int stop_error=nvme_controller_stop(c);
		if(stop_error){
			log_error("%s: NVMe probe cleanup deferred: %s",
				pdev->name,strerror(stop_error));
			return r;
		}
	}
	nvme_unregister_irq(c);
	pci_clear_master(pdev);
	pci_disable_device(pdev);
	pci_set_drvdata(pdev,NULL);
fail:
	free(c);
	return r;
}

int nvme_quiesce(pci_dev*pdev){
	nvme_controller*c=pci_get_drvdata(pdev);
	if(!c)return 0;
	return nvme_controller_stop(c);
}

static void nvme_remove(pci_dev*pdev){
	nvme_controller*c=pci_get_drvdata(pdev);
	int r;
	if(!c)return;
	if((r=nvme_controller_stop(c))!=0){
		log_error("%s: NVMe remove after quiesce failed: %s",pdev->name,strerror(r));
		return;
	}
	nvme_unregister_irq(c);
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
