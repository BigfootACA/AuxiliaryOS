/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synchronous VMware PVSCSI host, based on the Linux ring protocol. */

#define TAG "pvscsi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/mmio.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"pvscsi-protocol.h"

#define PVSCSI_SENSE_SIZE 32U
#define PVSCSI_MAX_TARGETS 16U
#define PVSCSI_COMMAND_TIMEOUT_MS 5000U

typedef struct pvscsi_host pvscsi_host;

struct pvscsi_host{
	pci_dev*pdev;
	device*dma_dev;
	uint8_t*mmio;
	scsi_host*scsi;
	pvscsi_rings_state*rings;
	dma_addr_t rings_dma;
	pvscsi_request*requests;
	dma_addr_t requests_dma;
	pvscsi_completion*completions;
	dma_addr_t completions_dma;
	uint8_t*sense;
	dma_addr_t sense_dma;
	mutex command_lock;
	spinlock completion_lock;
	completion command_complete;
	pvscsi_completion result;
	uint64_t expected_context;
	uint32_t next_context;
	int command_error;
	bool command_done;
	bool command_active;
	bool stopping;
	unsigned irq;
	bool vectors_allocated;
	bool irq_registered;
	unsigned irq_active;
};

static uint32_t pvs_read(pvscsi_host*p,unsigned offset){
	return pvscsi_le32_to_cpu(mmio_read32(p->mmio+offset));
}

static void pvs_write(pvscsi_host*p,unsigned offset,uint32_t value){
	mmio_write32(p->mmio+offset,pvscsi_cpu_to_le32(value));
}

static void pvs_command(pvscsi_host*p,unsigned command,const void*data,size_t length){
	const uint8_t*bytes=data;
	pvs_write(p,PVSCSI_REG_COMMAND,command);
	for(size_t i=0;i<length/sizeof(uint32_t);i++){
		uint32_t word;
		memcpy(&word,bytes+i*sizeof(word),sizeof(word));
		pvs_write(p,PVSCSI_REG_COMMAND_DATA,pvscsi_le32_to_cpu(word));
	}
}

static int pvs_adapter_reset(pvscsi_host*p){
	pvs_command(p,PVSCSI_CMD_ADAPTER_RESET,NULL,0);
	return pvs_read(p,PVSCSI_REG_COMMAND_STATUS)==UINT32_MAX?EIO:0;
}

static int pvs_setup_rings(pvscsi_host*p){
	pvscsi_setup_rings setup={0};
	uint32_t request_log2,completion_log2;
	if(
		((p->rings_dma|p->requests_dma|p->completions_dma)&(PAGE_SIZE-1U))!=0
	)return EINVAL;
	setup.request_pages=pvscsi_cpu_to_le32(PVSCSI_RING_PAGES);
	setup.completion_pages=pvscsi_cpu_to_le32(PVSCSI_RING_PAGES);
	setup.rings_state_pfn=pvscsi_cpu_to_le64(p->rings_dma>>PAGE_SIZE_BITS);
	setup.request_pfn[0]=pvscsi_cpu_to_le64(p->requests_dma>>PAGE_SIZE_BITS);
	setup.completion_pfn[0]=pvscsi_cpu_to_le64(p->completions_dma>>PAGE_SIZE_BITS);
	mem_barrier();
	pvs_command(p,PVSCSI_CMD_SETUP_RINGS,&setup,sizeof(setup));
	mem_barrier();
	request_log2=pvscsi_le32_to_cpu(p->rings->request_log2);
	completion_log2=pvscsi_le32_to_cpu(p->rings->completion_log2);
	return request_log2==5U&&completion_log2==7U?0:EIO;
}

static int pvs_status_error(const pvscsi_completion*result){
	uint16_t host_status=pvscsi_le16_to_cpu(result->host_status);
	uint16_t scsi_status=pvscsi_le16_to_cpu(result->scsi_status);
	if(host_status==PVSCSI_HOST_NO_TARGET)return ENODEV;
	if(
		host_status!=PVSCSI_HOST_SUCCESS&&host_status!=PVSCSI_HOST_LINKED&&
		host_status!=PVSCSI_HOST_LINKED_FLAG
	)return EIO;
	if(scsi_status==PVSCSI_SCSI_GOOD)return 0;
	if(scsi_status==PVSCSI_SCSI_BUSY)return EBUSY;
	if(scsi_status==PVSCSI_SCSI_RESERVATION)return EACCES;
	if(scsi_status==PVSCSI_SCSI_CHECK)return EIO;
	return EIO;
}

static void pvs_drain(pvscsi_host*p){
	uint32_t producer,consumer;
	uintn_t flags;
	if(!p||!p->rings)return;
	flags=spinlock_lock_irqsave(&p->completion_lock);
	producer=pvscsi_le32_to_cpu(p->rings->completion_producer);
	consumer=pvscsi_le32_to_cpu(p->rings->completion_consumer);
	mem_barrier();
	if(unlikely(producer-consumer>PVSCSI_COMPLETION_ENTRIES)){
		p->command_error=EPROTO;
		consumer=producer;
		__atomic_store_n(&p->command_done,true,__ATOMIC_RELEASE);
		complete(&p->command_complete);
	}
	while(consumer!=producer){
		pvscsi_completion result=p->completions[consumer&(PVSCSI_COMPLETION_ENTRIES-1U)];
		uint64_t context=pvscsi_le64_to_cpu(result.context);
		consumer++;
		if(
			__atomic_load_n(&p->command_active,__ATOMIC_ACQUIRE)&&
			context==p->expected_context
		){
			p->result=result;
			p->command_error=pvs_status_error(&result);
			__atomic_store_n(&p->command_done,true,__ATOMIC_RELEASE);
			complete(&p->command_complete);
		}
	}
	mem_barrier();
	p->rings->completion_consumer=pvscsi_cpu_to_le32(consumer);
	spinlock_unlock_irqrestore(&p->completion_lock,flags);
}

static bool pvs_irq(unsigned irq,void*argument){
	pvscsi_host*p=argument;
	uint32_t status;
	(void)irq;
	if(!p||!p->mmio)return false;
	__atomic_add_fetch(&p->irq_active,1,__ATOMIC_ACQUIRE);
	status=pvs_read(p,PVSCSI_REG_INTR_STATUS);
	if(!(status&PVSCSI_INTR_CMPL_MASK)){
		__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
		return false;
	}
	pvs_write(p,PVSCSI_REG_INTR_STATUS,status&PVSCSI_INTR_CMPL_MASK);
	pvs_drain(p);
	__atomic_sub_fetch(&p->irq_active,1,__ATOMIC_RELEASE);
	return true;
}

static void pvs_kick(pvscsi_host*p,uint8_t operation){
	if(
		operation==SCSI_OP_READ_10||operation==SCSI_OP_WRITE_10||
		operation==SCSI_OP_READ_16||operation==SCSI_OP_WRITE_16
	)pvs_write(p,PVSCSI_REG_KICK_RW,0);
	else pvs_write(p,PVSCSI_REG_KICK_NON_RW,0);
}

static int pvs_wait(pvscsi_host*p){
	uint64_t deadline=0;
	unsigned long spins=100000000UL;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+PVSCSI_COMMAND_TIMEOUT_MS;
	while(!__atomic_load_n(&p->command_done,__ATOMIC_ACQUIRE)){
		pvs_drain(p);
		if(__atomic_load_n(&p->command_done,__ATOMIC_ACQUIRE))break;
		if(deadline&&timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		if(!deadline&&!--spins)return ETIMEDOUT;
		if(sched_is_enabled()&&timer_is_initialized()){
			int r=wait_for_completion_timeout(&p->command_complete,1);
			if(r&&r!=ETIMEDOUT&&r!=EINTR&&r!=ENOTSUP)return r;
		}else cpu_relax();
	}
	return p->command_error;
}

static int pvs_recover(pvscsi_host*p){
	int r;
	pvs_write(p,PVSCSI_REG_INTR_MASK,0);
	if(p->irq_registered)irq_disable(p->irq);
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	r=pvs_adapter_reset(p);
	if(r)return r;
	memzero(p->rings,PAGE_SIZE);
	memzero(p->requests,PAGE_SIZE);
	memzero(p->completions,PAGE_SIZE);
	if((r=pvs_setup_rings(p))!=0)return r;
	pvs_write(p,PVSCSI_REG_INTR_STATUS,PVSCSI_INTR_CMPL_MASK);
	if(p->irq_registered)irq_enable(p->irq);
	pvs_write(p,PVSCSI_REG_INTR_MASK,PVSCSI_INTR_CMPL_MASK);
	return 0;
}

static int pvs_queuecommand(scsi_command*command){
	pvscsi_host*p;
	pvscsi_request*request;
	dma_addr_t data_dma=0;
	dma_direction data_direction=DMA_TO_DEVICE;
	uint32_t producer,consumer;
	size_t transferred;
	bool data_mapped=false;
	int r;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	p=command->device->host->hostdata;
	if(unlikely(
		!p||p->scsi!=command->device->host||command->cdb_len>sizeof(request->cdb)||
		!command->cdb_len||command->cdb_len>SCSI_MAX_CDB_SIZE||
		(command->data_len&&!command->data)||
		(command->direction==SCSI_DATA_NONE&&command->data_len)||
		command->direction>SCSI_DATA_FROM_DEVICE||
		command->device->target>=PVSCSI_MAX_TARGETS||command->device->lun>UINT8_MAX
	))return EINVAL;
	if(unlikely(__atomic_load_n(&p->stopping,__ATOMIC_ACQUIRE)))return ENODEV;
	if(unlikely(command->crypt_key||command->crypt_keyslot))return ENOTSUP;
	if((r=mutex_lock(&p->command_lock))!=0)return r;
	if(unlikely(__atomic_load_n(&p->stopping,__ATOMIC_ACQUIRE))){
		mutex_unlock(&p->command_lock);
		return ENODEV;
	}
	if(__atomic_load_n(&p->command_active,__ATOMIC_ACQUIRE)){
		mutex_unlock(&p->command_lock);
		return EBUSY;
	}
	producer=pvscsi_le32_to_cpu(p->rings->request_producer);
	consumer=pvscsi_le32_to_cpu(p->rings->completion_consumer);
	if(producer-consumer>=PVSCSI_REQUEST_ENTRIES){
		mutex_unlock(&p->command_lock);
		return EBUSY;
	}
	request=&p->requests[producer&(PVSCSI_REQUEST_ENTRIES-1U)];
	memzero(request,sizeof(*request));
	p->next_context++;
	if(!p->next_context)p->next_context++;
	p->expected_context=(uint64_t)p->next_context;
	request->context=pvscsi_cpu_to_le64(p->expected_context);
	request->data_length=pvscsi_cpu_to_le64(command->data_len);
	request->sense_length=pvscsi_cpu_to_le32(PVSCSI_SENSE_SIZE);
	request->sense_address=pvscsi_cpu_to_le64(p->sense_dma);
	if(command->data_len){
		data_direction=command->direction==SCSI_DATA_FROM_DEVICE?DMA_FROM_DEVICE:DMA_TO_DEVICE;
		data_dma=dma_map_single(p->dma_dev,command->data,command->data_len,data_direction);
		if(data_dma==UINT64_MAX){
			mutex_unlock(&p->command_lock);
			return EFAULT;
		}
		data_mapped=true;
	}
	request->data_address=pvscsi_cpu_to_le64(data_dma);
	memcpy(request->cdb,command->cdb,command->cdb_len);
	request->cdb_length=(uint8_t)command->cdb_len;
	request->lun[1]=(uint8_t)command->device->lun;
	request->target=(uint8_t)command->device->target;
	request->tag=PVSCSI_SIMPLE_QUEUE_TAG;
	request->flags=pvscsi_cpu_to_le32(
		command->direction==SCSI_DATA_FROM_DEVICE?PVSCSI_FLAG_DIR_TO_HOST:
		command->direction==SCSI_DATA_TO_DEVICE?PVSCSI_FLAG_DIR_TO_DEV:PVSCSI_FLAG_DIR_NONE
	);
	memzero(p->sense,PVSCSI_SENSE_SIZE);
	p->command_error=EIO;
	memzero(&p->result,sizeof(p->result));
	__atomic_store_n(&p->command_done,false,__ATOMIC_RELEASE);
	__atomic_store_n(&p->command_active,true,__ATOMIC_RELEASE);
	completion_reinit(&p->command_complete);
	mem_barrier();
	p->rings->request_producer=pvscsi_cpu_to_le32(producer+1U);
	mem_barrier();
	pvs_kick(p,command->cdb[0]);
	r=pvs_wait(p);
	if(r==ETIMEDOUT){
		int recover=pvs_recover(p);
		if(recover){
			__atomic_store_n(&p->stopping,true,__ATOMIC_RELEASE);
			pci_clear_master(p->pdev);
			log_warn("%s recovery failed: %s",p->pdev->name,strerror(recover));
		}
	}
	__atomic_store_n(&p->command_active,false,__ATOMIC_RELEASE);
	if(__atomic_load_n(&p->command_done,__ATOMIC_ACQUIRE)){
		uint16_t host_status=pvscsi_le16_to_cpu(p->result.host_status);
		transferred=pvscsi_le64_to_cpu(p->result.data_length);
		if(transferred>command->data_len){
			command->resid=command->data_len;
			if(!r)r=EPROTO;
		}else if(host_status==PVSCSI_HOST_UNDERRUN||host_status==PVSCSI_HOST_DATA_RUN)
			command->resid=command->data_len-transferred;
		else command->resid=transferred?command->data_len-transferred:0;
		command->sense_len=MIN((size_t)pvscsi_le32_to_cpu(p->result.sense_length),sizeof(command->sense));
		if(command->sense_len)memcpy(command->sense,p->sense,command->sense_len);
	}
	if(data_mapped)dma_unmap_single(p->dma_dev,data_dma,command->data_len,data_direction);
	command->result=r;
	mutex_unlock(&p->command_lock);
	return 0;
}

static const scsi_host_template pvs_host_template={
	.name="pvscsi",
	.queuecommand=pvs_queuecommand,
};

static void pvs_free_rings(pvscsi_host*p){
	if(!p)return;
	if(p->sense)dma_free_coherent(p->dma_dev,PVSCSI_SENSE_SIZE,p->sense,p->sense_dma);
	if(p->completions)dma_free_coherent(p->dma_dev,PAGE_SIZE,p->completions,p->completions_dma);
	if(p->requests)dma_free_coherent(p->dma_dev,PAGE_SIZE,p->requests,p->requests_dma);
	if(p->rings)dma_free_coherent(p->dma_dev,PAGE_SIZE,p->rings,p->rings_dma);
	p->sense=NULL,p->completions=NULL,p->requests=NULL,p->rings=NULL;
}

static int pvs_register_irq(pvscsi_host*p){
	int count,r;
	if(!irq_is_ready())return EPROBE_DEFER;
	pvs_write(p,PVSCSI_REG_INTR_MASK,0);
	count=pci_alloc_irq_vectors(p->pdev,1,1,PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY);
	if(count!=1)return count<0?-count:ENOSPC;
	p->vectors_allocated=true;
	if((r=pci_irq_vector(p->pdev,0))<0){
		pci_free_irq_vectors(p->pdev);
		p->vectors_allocated=false;
		return -r;
	}
	p->irq=(unsigned)r;
	if((r=irq_register(p->irq,pvs_irq,p,"pvscsi"))!=0){
		pci_free_irq_vectors(p->pdev);
		p->vectors_allocated=false;
		return r;
	}
	p->irq_registered=true;
	pvs_write(p,PVSCSI_REG_INTR_STATUS,PVSCSI_INTR_CMPL_MASK);
	irq_enable(p->irq);
	pvs_write(p,PVSCSI_REG_INTR_MASK,PVSCSI_INTR_CMPL_MASK);
	return 0;
}

static int pvs_probe(pci_dev*pdev,const struct pci_device_id*id){
	pvscsi_host*p;
	scsi_host*host;
	int r;
	(void)id;
	if(unlikely(!pdev||!(pdev->resource[0].flags&PCI_RESOURCE_MEM)||
		pci_resource_len(pdev,0)<PVSCSI_MMIO_SIZE))RET(ENODEV);
	if(unlikely(!(p=zalloc(sizeof(*p)))))RET(ENOMEM);
	p->pdev=pdev,p->dma_dev=pci_dma_device(pdev);
	mutex_init(&p->command_lock,"pvscsi-command");
	spinlock_init(&p->completion_lock);
	completion_init(&p->command_complete,"pvscsi-command");
	if((r=pci_enable_device(pdev))!=0)goto fail;
	if(!(p->mmio=pci_iomap(pdev,0))){r=EFAULT;goto disable;}
	pci_set_master(pdev);
	if((r=pvs_adapter_reset(p))!=0)goto disable;
	p->rings=dma_alloc_coherent(p->dma_dev,PAGE_SIZE,&p->rings_dma);
	p->requests=dma_alloc_coherent(p->dma_dev,PAGE_SIZE,&p->requests_dma);
	p->completions=dma_alloc_coherent(p->dma_dev,PAGE_SIZE,&p->completions_dma);
	p->sense=dma_alloc_coherent(p->dma_dev,PVSCSI_SENSE_SIZE,&p->sense_dma);
	if(!p->rings||!p->requests||!p->completions||!p->sense){r=ENOMEM;goto rings;}
	memzero(p->rings,PAGE_SIZE),memzero(p->requests,PAGE_SIZE),memzero(p->completions,PAGE_SIZE);
	if((r=pvs_setup_rings(p))!=0)goto rings;
	if((r=pvs_register_irq(p))!=0)goto rings;
	if(unlikely(!(host=scsi_host_alloc(&pvs_host_template,0)))){r=ENOMEM;goto irq;}
	p->scsi=host,host->hostdata=p,host->max_id=PVSCSI_MAX_TARGETS,
		host->max_lun=1,host->max_sectors=128;
	if((r=scsi_add_host(host,pci_dma_device(pdev)))!=0)goto host;
	pci_set_drvdata(pdev,p);
	if((r=scsi_scan_host(host))!=0&&r!=ENODEV)log_warn(
		"%s initial SCSI scan failed: %s",pdev->name,strerror(r));
	log_info("%s: VMware PVSCSI host %u, %u targets",pdev->name,host->host_no,host->max_id);
	return 0;
host:
	p->scsi=NULL;
	scsi_host_free(host);
irq:
	if(p->irq_registered){
		irq_disable(p->irq);
		(void)irq_unregister_handler(p->irq,pvs_irq,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->vectors_allocated){
		pci_free_irq_vectors(pdev);
		p->vectors_allocated=false;
	}
rings:
	pvs_adapter_reset(p);
	pci_clear_master(pdev);
	pvs_free_rings(p);
disable:
	pci_clear_master(pdev);
	pci_disable_device(pdev);
fail:
	free(p);
	return r;
}

static int pvs_quiesce(pci_dev*pdev){
	pvscsi_host*p=pci_get_drvdata(pdev);
	int r=0;
	if(!p)return 0;
	__atomic_store_n(&p->stopping,true,__ATOMIC_RELEASE);
	if((r=mutex_lock_uninterruptible(&p->command_lock))!=0)return r;
	if(p->mmio){
		pvs_write(p,PVSCSI_REG_INTR_MASK,0);
		if(p->irq_registered)irq_disable(p->irq);
		while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
		r=pvs_adapter_reset(p);
	}
	mutex_unlock(&p->command_lock);
	return r;
}

static void pvs_release_hardware(pvscsi_host*p){
	if(!p)return;
	pci_clear_master(p->pdev);
	pvs_free_rings(p);
	pci_disable_device(p->pdev);
	pci_set_drvdata(p->pdev,NULL);
}

static int pvs_deferred_release(void*argument){
	pvscsi_host*p=argument;
	int r;
	if(!p||!p->scsi)return EINVAL;
	while((r=scsi_remove_host(p->scsi))==EBUSY)task_msleep(100);
	if(r){
		log_warn("deferred PVSCSI host removal failed: %s",strerror(r));
		return r;
	}
	scsi_host_free(p->scsi);
	p->scsi=NULL;
	pvs_release_hardware(p);
	free(p);
	return 0;
}

static void pvs_remove(pci_dev*pdev){
	pvscsi_host*p=pci_get_drvdata(pdev);
	if(!p)return;
	(void)pvs_quiesce(pdev);
	if(p->irq_registered){
		irq_disable(p->irq);
		(void)irq_unregister_handler(p->irq,pvs_irq,p);
		p->irq_registered=false;
	}
	while(__atomic_load_n(&p->irq_active,__ATOMIC_ACQUIRE))cpu_relax();
	if(p->vectors_allocated){
		pci_free_irq_vectors(pdev);
		p->vectors_allocated=false;
	}
	if(p->scsi){
		int r=scsi_remove_host(p->scsi);
		if(r){
			task*worker=task_create_kernel("pvscsi-remove",pvs_deferred_release,p);
			if(worker&&task_start(worker)==0){
				return;
			}
			if(worker)task_free(worker);
			log_warn("%s SCSI host removal deferred but no worker is available: %s",pdev->name,strerror(r));
			return;
		}
		scsi_host_free(p->scsi);
		p->scsi=NULL;
	}
	pvs_release_hardware(p);
	free(p);
}

static const struct pci_device_id pvs_ids[]={
	{.vendor=PVSCSI_PCI_VENDOR,.device=PVSCSI_PCI_DEVICE,
		.subvendor=PCI_ANY_ID,.subdevice=PCI_ANY_ID},
	{},
};

static pci_driver pvs_driver={
	.name="pvscsi",
	.id_table=pvs_ids,
	.probe=pvs_probe,
	.quiesce=pvs_quiesce,
	.remove=pvs_remove,
};

REGISTER_PCI_DRIVER(pvs_driver);
