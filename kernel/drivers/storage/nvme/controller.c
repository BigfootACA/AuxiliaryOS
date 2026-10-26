/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * NVMe controller and queue management, based on Linux pci.c/core.c.
 */

#define TAG "nvme"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<kernel/soc/dma.h>
#include<platform.h>
#include"nvme.h"

static uint32_t nvme_read32(nvme_controller*c,unsigned offset){
	return mmio_read32(c->bar+offset);
}

static void nvme_write32(nvme_controller*c,unsigned offset,uint32_t value){
	mmio_write32(c->bar+offset,value);
}

static int nvme_wait_status(nvme_controller*c,uint32_t mask,uint32_t value,unsigned timeout){
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+timeout:0;
	unsigned spins=20000000U;
	for(;;){
		uint32_t status=nvme_read32(c,NVME_REG_CSTS);
		if((status&NVME_CSTS_FATAL)&&value!=0U)return EIO;
		if((status&mask)==value)return 0;
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		}else if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
}

static void nvme_queue_release(nvme_queue*q){
	nvme_controller*c=q?q->controller:NULL;
	if(!q||!c)return;
	if(q->submission)dma_free_coherent(c->dma_device,q->depth*sizeof(*q->submission),q->submission,q->submission_dma);
	if(q->completion)dma_free_coherent(c->dma_device,q->depth*sizeof(*q->completion),q->completion,q->completion_dma);
	if(q->prp_list)dma_free_coherent(c->dma_device,NVME_PAGE_SIZE,q->prp_list,q->prp_list_dma);
	memset(q,0,sizeof(*q));
}

static int nvme_queue_allocate(nvme_controller*c,nvme_queue*q,uint16_t id,uint16_t depth){
	if(unlikely(!c||!q||depth<2U))return EINVAL;
	memset(q,0,sizeof(*q));
	q->controller=c,q->id=id,q->depth=depth,q->completion_phase=1;
	mutex_init(&q->lock,id?"nvme-io":"nvme-admin");
	q->submission=dma_alloc_coherent(c->dma_device,depth*sizeof(*q->submission),&q->submission_dma);
	q->completion=dma_alloc_coherent(c->dma_device,depth*sizeof(*q->completion),&q->completion_dma);
	q->prp_list=dma_alloc_coherent(c->dma_device,NVME_PAGE_SIZE,&q->prp_list_dma);
	if(unlikely(!q->submission||!q->completion||!q->prp_list)){
		nvme_queue_release(q);
		return ENOMEM;
	}
	if((q->submission_dma&(NVME_PAGE_SIZE-1U))||(q->completion_dma&(NVME_PAGE_SIZE-1U))||(q->prp_list_dma&(NVME_PAGE_SIZE-1U))){
		nvme_queue_release(q);
		return EFAULT;
	}
	memset(q->submission,0,depth*sizeof(*q->submission));
	memset(q->completion,0,depth*sizeof(*q->completion));
	memset(q->prp_list,0,NVME_PAGE_SIZE);
	return 0;
}

static void nvme_ring_submission(nvme_queue*q){
	nvme_controller*c=q->controller;
	unsigned offset=NVME_REG_DBS+q->id*2U*c->doorbell_stride;
	dma_sync_single_for_device(c->dma_device,q->submission_dma,q->depth*sizeof(*q->submission),DMA_TO_DEVICE);
	mem_barrier();
	nvme_write32(c,offset,q->submission_tail);
}

static void nvme_ring_completion(nvme_queue*q){
	nvme_controller*c=q->controller;
	unsigned offset=NVME_REG_DBS+(q->id*2U+1U)*c->doorbell_stride;
	mem_barrier();
	nvme_write32(c,offset,q->completion_head);
}

int nvme_queue_command(nvme_queue*q,nvme_command*command,nvme_completion*result){
	nvme_controller*c=q?q->controller:NULL;
	nvme_completion*completion;
	uint16_t command_id;
	uint64_t deadline;
	unsigned spins=20000000U;
	int r;
	if(unlikely(!q||!c||!command||!result))return EINVAL;
	if(unlikely(c->failed))return EIO;
	if((r=mutex_lock_uninterruptible(&q->lock))!=0)return r;
	command_id=q->command_id++;
	if(!command_id)command_id=q->command_id++;
	command->command_id=nvme_le16(command_id);
	q->submission[q->submission_tail]=*command;
	dma_sync_single_for_device(c->dma_device,q->submission_dma+q->submission_tail*sizeof(*command),sizeof(*command),DMA_TO_DEVICE);
	q->submission_tail=(q->submission_tail+1U)%q->depth;
	nvme_ring_submission(q);
	deadline=timer_is_initialized()?timer_read_milliseconds()+NVME_TIMEOUT_MS:0;
	for(;;){
		dma_sync_single_for_cpu(c->dma_device,q->completion_dma,q->depth*sizeof(*q->completion),DMA_FROM_DEVICE);
		completion=&q->completion[q->completion_head];
		if(((nvme_le16(completion->status)>>0)&1U)==q->completion_phase){
			uint16_t status=nvme_le16(completion->status);
			q->completion_head=(q->completion_head+1U)%q->depth;
			if(!q->completion_head)q->completion_phase^=1U;
			nvme_ring_completion(q);
			if(nvme_le16(completion->command_id)!=command_id){
				c->failed=true;
				r=EIO;
				break;
			}
			*result=*completion;
			r=(status&0xfffeU)?EIO:0;
			break;
		}
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline){
				c->failed=true;
				r=ETIMEDOUT;
				break;
			}
		}else if(!--spins){
			c->failed=true;
			r=ETIMEDOUT;
			break;
		}
		cpu_relax();
	}
	mutex_unlock(&q->lock);
	return r;
}

static int nvme_disable(nvme_controller*c){
	uint32_t cc=nvme_read32(c,NVME_REG_CC);
	if(!(cc&NVME_CC_ENABLE))return 0;
	nvme_write32(c,NVME_REG_CC,cc&~NVME_CC_ENABLE);
	return nvme_wait_status(c,NVME_CSTS_READY,0,c->ready_timeout);
}

static int nvme_enable(nvme_controller*c){
	uint32_t cc;
	uint64_t command_sets=(c->capabilities>>37)&0xffU;
	if(!(command_sets&BIT(0)))return ENOTSUP;
	cc=(6U<<NVME_CC_IOSQES_SHIFT)|(4U<<NVME_CC_IOCQES_SHIFT)|NVME_CC_ENABLE;
	nvme_write32(c,NVME_REG_CC,cc);
	return nvme_wait_status(c,NVME_CSTS_READY,NVME_CSTS_READY,c->ready_timeout);
}

static int nvme_admin(nvme_controller*c,nvme_command*command,void*buffer,size_t length,nvme_completion*result){
	if(unlikely(!c||!command||!result))return EINVAL;
	if(buffer){
		if(length>NVME_PAGE_SIZE)return E2BIG;
		command->prp1=nvme_le64(c->identify_dma);
		dma_sync_single_for_device(c->dma_device,c->identify_dma,length,DMA_FROM_DEVICE);
	}
	return nvme_queue_command(&c->admin,command,result);
}

static int nvme_identify_controller(nvme_controller*c){
	nvme_command command={0};
	nvme_completion completion={0};
	nvme_id_controller*identify;
	command.opcode=NVME_ADMIN_IDENTIFY;
	command.admin.cdw10=nvme_le32(NVME_IDENTIFY_CONTROLLER);
	if(nvme_admin(c,&command,c->identify_buffer,NVME_PAGE_SIZE,&completion)!=0)return EIO;
	dma_sync_single_for_cpu(c->dma_device,c->identify_dma,NVME_PAGE_SIZE,DMA_FROM_DEVICE);
	identify=c->identify_buffer;
	size_t length;
	length=strnlen(identify->serial,sizeof(identify->serial));
	while(length&&(identify->serial[length-1]==' '||!identify->serial[length-1]))length--;
	memcpy(c->serial,identify->serial,length),c->serial[length]=0;
	length=strnlen(identify->model,sizeof(identify->model));
	while(length&&(identify->model[length-1]==' '||!identify->model[length-1]))length--;
	memcpy(c->model,identify->model,length),c->model[length]=0;
	length=strnlen(identify->firmware,sizeof(identify->firmware));
	while(length&&(identify->firmware[length-1]==' '||!identify->firmware[length-1]))length--;
	memcpy(c->firmware,identify->firmware,length),c->firmware[length]=0;
	c->namespace_total=nvme_le32(identify->namespace_count);
	c->max_transfer=NVME_BOUNCE_SIZE;
	if(identify->mdts&&identify->mdts<16U){
		uint64_t bytes=(uint64_t)NVME_PAGE_SIZE<<identify->mdts;
		if(bytes<c->max_transfer)c->max_transfer=(uint32_t)bytes;
	}
	return c->namespace_total?0:ENODEV;
}

static int nvme_set_queue_count(nvme_controller*c){
	nvme_command command={0};
	nvme_completion completion={0};
	command.opcode=NVME_ADMIN_SET_FEATURES;
	command.admin.cdw10=nvme_le32(NVME_FEATURE_NUM_QUEUES);
	command.admin.cdw11=nvme_le32(0);
	return nvme_admin(c,&command,NULL,0,&completion);
}

static int nvme_create_io_queues(nvme_controller*c){
	nvme_command command={0};
	nvme_completion completion={0};
	command.opcode=NVME_ADMIN_CREATE_CQ;
	command.prp1=nvme_le64(c->io.completion_dma);
	command.admin.cdw10=nvme_le32(((uint32_t)(c->io.depth-1U)<<16)|c->io.id);
	command.admin.cdw11=nvme_le32(1U);
	if(nvme_admin(c,&command,NULL,0,&completion)!=0)return EIO;
	memset(&command,0,sizeof(command));
	command.opcode=NVME_ADMIN_CREATE_SQ;
	command.prp1=nvme_le64(c->io.submission_dma);
	command.admin.cdw10=nvme_le32(((uint32_t)(c->io.depth-1U)<<16)|c->io.id);
	command.admin.cdw11=nvme_le32(((uint32_t)c->io.id<<16)|1U);
	return nvme_admin(c,&command,NULL,0,&completion);
}

int nvme_controller_start(nvme_controller*c){
	uint64_t cap;
	uint16_t admin_depth;
	uint16_t queue_depth;
	int r;
	if(unlikely(!c||!c->bar||!c->dma_device))return EINVAL;
	cap=c->capabilities=mmio_read64(c->bar+NVME_REG_CAP);
	c->doorbell_stride=4U<<((cap>>32)&0xfU);
	c->ready_timeout=(((cap>>24)&0xffU)*500U)?:NVME_TIMEOUT_MS;
	if(c->doorbell_stride<4U||c->doorbell_stride>4096U)return EINVAL;
	if(((cap>>48)&0xfU)>0U)return ENOTSUP;
	admin_depth=(uint16_t)(((cap&0xffffU)+1U)>NVME_ADMIN_DEPTH?NVME_ADMIN_DEPTH:(cap&0xffffU)+1U);
	if(admin_depth<2U)return ENOSPC;
	if((r=nvme_queue_allocate(c,&c->admin,0,admin_depth))!=0)return r;
	if((r=nvme_disable(c))!=0)goto fail;
	nvme_write32(c,NVME_REG_AQA,((admin_depth-1U)<<16)|(admin_depth-1U));
	mmio_write64(c->bar+NVME_REG_ASQ,nvme_le64(c->admin.submission_dma));
	mmio_write64(c->bar+NVME_REG_ACQ,nvme_le64(c->admin.completion_dma));
	if((r=nvme_enable(c))!=0)goto fail;
	c->enabled=true;
	c->identify_buffer=dma_alloc_coherent(c->dma_device,NVME_PAGE_SIZE,&c->identify_dma);
	c->namespace_buffer=dma_alloc_coherent(c->dma_device,NVME_PAGE_SIZE,&c->namespace_dma);
	c->data_buffer=dma_alloc_coherent(c->dma_device,NVME_BOUNCE_SIZE,&c->data_dma);
	if(!c->identify_buffer||!c->namespace_buffer||!c->data_buffer){
		r=ENOMEM;
		goto fail;
	}
	if((c->identify_dma&(NVME_PAGE_SIZE-1U))||(c->namespace_dma&(NVME_PAGE_SIZE-1U))||(c->data_dma&(NVME_PAGE_SIZE-1U))){
		r=EFAULT;
		goto fail;
	}
	if((r=nvme_identify_controller(c))!=0)goto fail;
	if((r=nvme_set_queue_count(c))!=0)goto fail;
	queue_depth=(uint16_t)(((cap&0xffffU)+1U)>NVME_IO_DEPTH?NVME_IO_DEPTH:(cap&0xffffU)+1U);
	if((r=nvme_queue_allocate(c,&c->io,1,queue_depth))!=0)goto fail;
	if((r=nvme_create_io_queues(c))!=0)goto fail;
	return 0;
fail:
	(void)nvme_controller_stop(c);
	return r;
}

int nvme_controller_quiesce(nvme_controller*c){
	int first_error=0;
	if(unlikely(!c))return EINVAL;
	for(unsigned i=0;i<c->namespace_count;i++)if(c->namespaces[i]){
		int r=del_disk(&c->namespaces[i]->disk);
		if(r&&!first_error)first_error=r;
	}
	return first_error;
}

int nvme_controller_stop(nvme_controller*c){
	int r;
	if(unlikely(!c))return EINVAL;
	if((r=nvme_controller_quiesce(c))!=0)return r;
	for(unsigned i=0;i<c->namespace_count;i++)if(c->namespaces[i]){
		free(c->namespaces[i]);
		c->namespaces[i]=NULL;
	}
	c->namespace_count=0;
	if(c->bar&&c->enabled)(void)nvme_disable(c);
	if(c->data_buffer)dma_free_coherent(c->dma_device,NVME_BOUNCE_SIZE,c->data_buffer,c->data_dma);
	if(c->namespace_buffer)dma_free_coherent(c->dma_device,NVME_PAGE_SIZE,c->namespace_buffer,c->namespace_dma);
	if(c->identify_buffer)dma_free_coherent(c->dma_device,NVME_PAGE_SIZE,c->identify_buffer,c->identify_dma);
	nvme_queue_release(&c->io);
	nvme_queue_release(&c->admin);
	c->data_buffer=NULL,c->namespace_buffer=NULL,c->identify_buffer=NULL,c->enabled=false;
	return 0;
}
