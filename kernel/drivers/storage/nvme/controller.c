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
#include<kernel/soc/cpu.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/soc/dma.h>
#include<kernel/storage/nvme.h>
#include<platform.h>
#include"nvme.h"

#ifdef CONFIG_FULL_SELFTEST
void nvme_test_set_wait_hook(nvme_controller *controller,
	nvme_test_wait_fn hook){
	if(controller)
		__atomic_store_n(&controller->test_wait_hook,hook,__ATOMIC_RELEASE);
}
#endif

static void nvme_wait_pause(void){
	if(sched_is_enabled()&&timer_is_initialized()&&task_current()&&
		!cpu_get_current()->atomic_depth)task_msleep(1);
	else task_yield_if_safe();
}

static uint32_t nvme_read32(nvme_controller*c,unsigned offset){
	return mmio_read32(c->bar+offset);
}

static void nvme_write32(nvme_controller*c,unsigned offset,uint32_t value){
	mmio_write32(c->bar+offset,value);
}

/* A set bit masks in INTMS and unmasks in INTMC; with MSI-X neither may be touched. */
void nvme_mask_irq(nvme_controller*c,bool masked){
	if(c->pci&&c->pci->irq_mode==PCI_IRQ_MSIX)return;
	nvme_write32(c,masked?NVME_REG_INTMS:NVME_REG_INTMC,UINT32_MAX);
}

static bool nvme_queue_completion_pending(nvme_queue*q){
	nvme_completion*completion;
	uint16_t status,head;
	uint8_t phase;
	uintn_t flags;
	if(!q||!q->controller||!q->completion)return false;
	flags=spinlock_lock_irqsave(&q->irq_lock);
	head=q->completion_head,phase=q->completion_phase;
	spinlock_unlock_irqrestore(&q->irq_lock,flags);
	if(head>=q->depth)return false;
	dma_sync_single_for_cpu(q->controller->dma_device,q->completion_dma,
		q->depth*sizeof(*q->completion),DMA_FROM_DEVICE);
	completion=&q->completion[head];
	status=nvme_le16(completion->status);
	return (status&1U)==phase;
}

bool nvme_controller_irq(unsigned irq,void*arg){
	nvme_controller*c=arg;
	bool handled=false;
	(void)irq;
	if(!c||!c->bar)return false;
	if(nvme_queue_completion_pending(&c->admin)){
		complete(&c->admin.irq_event);
		handled=true;
	}
	if(nvme_queue_completion_pending(&c->io)){
		complete(&c->io.irq_event);
		handled=true;
	}
	return handled;
}

#ifdef CONFIG_FULL_SELFTEST
bool nvme_test_irq(nvme_controller*controller){
	return nvme_controller_irq(0,controller);
}
#endif

static int nvme_wait_status(nvme_controller*c,uint32_t mask,uint32_t value,unsigned timeout){
	uint64_t deadline=timer_is_initialized()?timer_read_milliseconds()+timeout:0;
	unsigned spins=20000000U;
#ifdef CONFIG_FULL_SELFTEST
	nvme_test_wait_fn hook=__atomic_load_n(&c->test_wait_hook,__ATOMIC_ACQUIRE);
	if(hook){
		int r=hook(c,mask,value);
		if(r!=NVME_TEST_WAIT_NORMAL)return r;
	}
#endif
	for(;;){
		uint32_t status=nvme_read32(c,NVME_REG_CSTS);
		if((status&NVME_CSTS_FATAL)&&value!=0U)return EIO;
		if((status&mask)==value)return 0;
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		}else if(!--spins)return ETIMEDOUT;
		nvme_wait_pause();
	}
}

bool nvme_controller_release_allowed(bool enabled,int disable_error){
	return !enabled||!disable_error;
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
	spinlock_init(&q->irq_lock);
	completion_init(&q->irq_event,id?"nvme-io-irq":"nvme-admin-irq");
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
	nvme_write32(c,offset,__atomic_load_n(&q->completion_head,__ATOMIC_ACQUIRE));
}

static bool nvme_queue_pop_completion(nvme_queue*q,nvme_completion*result){
	nvme_completion*completion;
	uint16_t status,head;
	uint8_t phase;
	uintn_t flags;
	dma_sync_single_for_cpu(q->controller->dma_device,q->completion_dma,
		q->depth*sizeof(*q->completion),DMA_FROM_DEVICE);
	flags=spinlock_lock_irqsave(&q->irq_lock);
	head=q->completion_head,phase=q->completion_phase;
	completion=&q->completion[head];
	status=nvme_le16(completion->status);
	if((status&1U)!=phase){
		spinlock_unlock_irqrestore(&q->irq_lock,flags);
		return false;
	}
	*result=*completion;
	head=(head+1U)%q->depth;
	if(!head)q->completion_phase=phase^1U;
	__atomic_store_n(&q->completion_head,head,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&q->irq_lock,flags);
	nvme_ring_completion(q);
	return true;
}

static int nvme_queue_wait_event(
	nvme_queue*q,uint64_t deadline,uint64_t timeout_ms
){
	int r;
#ifdef CONFIG_FULL_SELFTEST
	if(q->test_before_wait)q->test_before_wait(q);
#endif
	if(q->controller->polling){
		if(!timer_is_initialized()||timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		nvme_wait_pause();
		return 0;
	}
	if(timer_is_initialized()){
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)return ETIMEDOUT;
		r=wait_for_completion_timeout(&q->irq_event,deadline-now);
		if(r==ENOTSUP)
			r=wait_for_completion_cycle_timeout(
				&q->irq_event,deadline-now);
		if(r==ENOTSUP)r=ETIMEDOUT;
		return r;
	}
	r=wait_for_completion_cycle_timeout(&q->irq_event,timeout_ms);
	return r==ENOTSUP?ETIMEDOUT:r;
}

static int nvme_queue_submit_locked(
	nvme_queue*q,nvme_command*command,nvme_completion*result,uint32_t timeout_ms,
	uint16_t ignore_id,bool*ignored,uint16_t*submitted_id
){
	nvme_controller*c=q->controller;
	nvme_completion completion;
	uint16_t command_id;
	uint64_t deadline;
	int wait;
	command_id=q->command_id++;
	if(!command_id)command_id=q->command_id++;
	if(submitted_id)*submitted_id=command_id;
	command->command_id=nvme_le16(command_id);
	q->submission[q->submission_tail]=*command;
	dma_sync_single_for_device(c->dma_device,
		q->submission_dma+q->submission_tail*sizeof(*command),sizeof(*command),DMA_TO_DEVICE);
	q->submission_tail=(q->submission_tail+1U)%q->depth;
	nvme_ring_submission(q);
	deadline=timer_is_initialized()?timer_read_milliseconds()+timeout_ms:0;
	for(;;){
		if(nvme_queue_pop_completion(q,&completion)){
			uint16_t completion_id=nvme_le16(completion.command_id);
			uint16_t status=nvme_le16(completion.status);
			if(completion_id==command_id){
				*result=completion;
				return (status&0xfffeU)?EIO:0;
			}
			if(ignore_id&&completion_id==ignore_id){
				if(ignored)*ignored=true;
				continue;
			}
			return EPROTO;
		}
		wait=nvme_queue_wait_event(q,deadline,timeout_ms);
		if(wait)return wait;
	}
}

static int nvme_queue_command_raw(
	nvme_queue*q,nvme_command*command,nvme_completion*result,uint32_t timeout_ms,
	uint16_t ignore_id,bool*ignored,uint16_t*submitted_id
){
	int r;
	if(!q||!q->controller||!command||!result)return EINVAL;
	if(!timeout_ms)timeout_ms=NVME_TIMEOUT_MS;
	else if(timeout_ms>NVME_TIMEOUT_MAX_MS)timeout_ms=NVME_TIMEOUT_MAX_MS;
	if((r=mutex_lock_uninterruptible(&q->lock))!=0)return r;
	r=nvme_queue_submit_locked(q,command,result,timeout_ms,ignore_id,ignored,submitted_id);
	mutex_unlock(&q->lock);
	return r;
}

static int nvme_queue_wait_existing(nvme_queue*q,uint16_t command_id,uint32_t timeout_ms){
	nvme_completion completion;
	uint64_t deadline;
	int r,wait;
	if(!q||!q->controller||!command_id)return EINVAL;
	if(!timeout_ms)timeout_ms=NVME_TIMEOUT_MS;
	else if(timeout_ms>NVME_TIMEOUT_MAX_MS)timeout_ms=NVME_TIMEOUT_MAX_MS;
	if((r=mutex_lock_uninterruptible(&q->lock))!=0)return r;
	deadline=timer_is_initialized()?timer_read_milliseconds()+timeout_ms:0;
	for(;;){
		if(nvme_queue_pop_completion(q,&completion)){
			r=nvme_le16(completion.command_id)==command_id?0:EPROTO;
			break;
		}
		wait=nvme_queue_wait_event(q,deadline,timeout_ms);
		if(wait){r=wait;break;}
	}
	mutex_unlock(&q->lock);
	return r;
}

static int nvme_abort_timed_out(void*argument,uint16_t queue_id,uint16_t command_id){
	nvme_controller*c=argument;
	nvme_queue*q;
	nvme_command command={0};
	nvme_completion completion={0};
	bool target_completed=false;
	int r;
	if(!c||queue_id>1U)return EINVAL;
	q=queue_id?&c->io:&c->admin;
	command.opcode=NVME_ADMIN_ABORT;
	command.admin.cdw10=nvme_le32(((uint32_t)command_id<<16)|queue_id);
	r=nvme_queue_command_raw(&c->admin,&command,&completion,NVME_TIMEOUT_MS,
		queue_id?0:command_id,&target_completed,NULL);
	if(r)return r;
	if(target_completed)return 0;
	return nvme_queue_wait_existing(q,command_id,NVME_TIMEOUT_MS);
}

static int nvme_reset_timed_out(void*argument){
	return nvme_controller_reinitialize(argument);
}

int nvme_queue_command_timeout(
	nvme_queue*q,nvme_command*command,nvme_completion*result,uint32_t timeout_ms
){
	nvme_controller*c=q?q->controller:NULL;
	uint16_t command_id=0;
	int r;
	if(unlikely(!q||!c||!command||!result))return EINVAL;
	if(unlikely(c->stopping||!c->enabled))return ENODEV;
	if(unlikely(c->failed&&!c->recovering))return EIO;
	r=nvme_queue_command_raw(q,command,result,timeout_ms,0,NULL,&command_id);
	if(r==ETIMEDOUT||r==EPROTO){
		if(c->stopping){
			c->failed=true;
			return r;
		}
		if(c->namespace_count&&!c->recovering){
			int recovery=nvme_timeout_recover(&c->failed,&c->recovering,c,
				nvme_abort_timed_out,nvme_reset_timed_out,q->id,command_id);
			if(recovery)c->failed=true;
		}else c->failed=true;
	}
	return r;
}

int nvme_queue_command(nvme_queue*q,nvme_command*command,nvme_completion*result){
	return nvme_queue_command_timeout(q,command,result,NVME_TIMEOUT_MS);
}

static int nvme_disable(nvme_controller*c){
	uint32_t cc=nvme_read32(c,NVME_REG_CC);
	if(cc&NVME_CC_ENABLE)nvme_write32(c,NVME_REG_CC,cc&~NVME_CC_ENABLE);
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
	/* Physically contiguous; unless polling, interrupt on vector 0 as completions are waited for. */
	command.admin.cdw11=nvme_le32(c->polling?1U:3U);
	if(nvme_admin(c,&command,NULL,0,&completion)!=0)return EIO;
	memset(&command,0,sizeof(command));
	command.opcode=NVME_ADMIN_CREATE_SQ;
	command.prp1=nvme_le64(c->io.submission_dma);
	command.admin.cdw10=nvme_le32(((uint32_t)(c->io.depth-1U)<<16)|c->io.id);
	command.admin.cdw11=nvme_le32(((uint32_t)c->io.id<<16)|1U);
	return nvme_admin(c,&command,NULL,0,&completion);
}

static void nvme_queue_reset(nvme_queue*q){
	nvme_controller*c=q->controller;
	uintn_t flags;
	memset(q->submission,0,q->depth*sizeof(*q->submission));
	memset(q->completion,0,q->depth*sizeof(*q->completion));
	memset(q->prp_list,0,NVME_PAGE_SIZE);
	flags=spinlock_lock_irqsave(&q->irq_lock);
	q->submission_tail=0,q->completion_head=0,q->completion_phase=1,q->command_id=0;
	spinlock_unlock_irqrestore(&q->irq_lock,flags);
	completion_reinit(&q->irq_event);
	dma_sync_single_for_device(c->dma_device,q->submission_dma,
		q->depth*sizeof(*q->submission),DMA_TO_DEVICE);
	dma_sync_single_for_device(c->dma_device,q->completion_dma,
		q->depth*sizeof(*q->completion),DMA_FROM_DEVICE);
	dma_sync_single_for_device(c->dma_device,q->prp_list_dma,NVME_PAGE_SIZE,DMA_TO_DEVICE);
}

int nvme_controller_reinitialize(nvme_controller*c){
	int r;
	if(!c||!c->bar||!c->admin.submission||!c->admin.completion||
		!c->io.submission||!c->io.completion)return EINVAL;
	if(c->stopping)return EBUSY;
	if(!c->enabled)return ENODEV;
	/* Hardware ownership remains ours until disable confirms RDY==0. */
	if((r=nvme_disable(c))!=0){
		c->failed=true;
		return r;
	}
	c->enabled=false;
	nvme_mask_irq(c,true);
	nvme_queue_reset(&c->admin);
	nvme_queue_reset(&c->io);
	nvme_write32(c,NVME_REG_AQA,
		((c->admin.depth-1U)<<16)|(c->admin.depth-1U));
	mmio_write64(c->bar+NVME_REG_ASQ,nvme_le64(c->admin.submission_dma));
	mmio_write64(c->bar+NVME_REG_ACQ,nvme_le64(c->admin.completion_dma));
	c->enabled=true;
	if((r=nvme_enable(c))!=0)goto failed;
	nvme_mask_irq(c,c->polling);
	if((r=nvme_set_queue_count(c))!=0)goto failed;
	if((r=nvme_create_io_queues(c))!=0)goto failed;
	return 0;
failed:
	if(c->enabled){
		int disable_error=nvme_disable(c);
		if(!disable_error)c->enabled=false;
	}
	c->failed=true;
	return r;
}

int nvme_controller_start(nvme_controller*c){
	uint64_t cap;
	uint16_t admin_depth;
	uint16_t queue_depth;
	int r;
	if(unlikely(!c||!c->bar||!c->dma_device))return EINVAL;
	c->stopping=false;
	cap=c->capabilities=mmio_read64(c->bar+NVME_REG_CAP);
	c->doorbell_stride=4U<<((cap>>32)&0xfU);
	c->ready_timeout=(((cap>>24)&0xffU)*500U)?:NVME_TIMEOUT_MS;
	if(c->doorbell_stride<4U||c->doorbell_stride>4096U)return EINVAL;
	if(((cap>>48)&0xfU)>0U)return ENOTSUP;
	admin_depth=(uint16_t)(((cap&0xffffU)+1U)>NVME_ADMIN_DEPTH?NVME_ADMIN_DEPTH:(cap&0xffffU)+1U);
	if(admin_depth<2U)return ENOSPC;
	if((r=nvme_queue_allocate(c,&c->admin,0,admin_depth))!=0)return r;
	/* Queue addresses are published below; retain ownership across every
	 * controller transition until a successful disable confirms quiescence. */
	c->enabled=true;
	if((r=nvme_disable(c))!=0)goto fail;
	nvme_write32(c,NVME_REG_AQA,((admin_depth-1U)<<16)|(admin_depth-1U));
	mmio_write64(c->bar+NVME_REG_ASQ,nvme_le64(c->admin.submission_dma));
	mmio_write64(c->bar+NVME_REG_ACQ,nvme_le64(c->admin.completion_dma));
	if((r=nvme_enable(c))!=0)goto fail;
	nvme_mask_irq(c,c->polling);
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
	{
		int stop_error=nvme_controller_stop(c);
		return stop_error?stop_error:r;
	}
}

uint32_t nvme_disk_version(gendisk*disk){
	nvme_namespace*n=disk?disk->private:NULL;
	if(!disk||disk->ops!=&nvme_block_ops||!n||!n->controller||!n->controller->bar)return 0;
	return nvme_read32(n->controller,NVME_REG_VS);
}

int nvme_disk_passthru_identify(
	gendisk*disk,uint32_t namespace_id,uint8_t cns,void*buffer,size_t length,
	uint32_t result[4],uint32_t*version,uint32_t timeout_ms
){
	nvme_namespace*n=disk?disk->private:NULL;
	nvme_controller*c=n?n->controller:NULL;
	nvme_command command={0};
	nvme_completion completion={0};
	int r;
	if(!disk||disk->ops!=&nvme_block_ops||!n||!c||!buffer||!result||!version||
		length!=NVME_PAGE_SIZE)return EINVAL;
	if(cns==NVME_IDENTIFY_CONTROLLER){
		if(namespace_id)return EINVAL;
	}else if(cns==NVME_IDENTIFY_NAMESPACE){
		if(namespace_id!=n->id)return EINVAL;
	}else return ENOTSUP;
	if((r=mutex_lock_uninterruptible(&c->controller_lock))!=0)return r;
	if(c->failed||!c->enabled||c->stopping){
		mutex_unlock(&c->controller_lock);
		return ENODEV;
	}
	memzero(c->data_buffer,NVME_PAGE_SIZE);
	command.opcode=NVME_ADMIN_IDENTIFY;
	command.nsid=nvme_le32(namespace_id);
	command.admin.cdw10=nvme_le32(cns);
	command.prp1=nvme_le64(c->data_dma);
	dma_sync_single_for_device(c->dma_device,c->data_dma,NVME_PAGE_SIZE,DMA_FROM_DEVICE);
	r=nvme_queue_command_timeout(&c->admin,&command,&completion,timeout_ms);
	if(!r){
		dma_sync_single_for_cpu(c->dma_device,c->data_dma,NVME_PAGE_SIZE,DMA_FROM_DEVICE);
		memcpy(buffer,c->data_buffer,NVME_PAGE_SIZE);
		result[0]=nvme_le32((uint32_t)completion.result);
		result[1]=nvme_le32((uint32_t)(completion.result>>32));
		result[2]=(uint32_t)nvme_le16(completion.sq_head)|
			(uint32_t)nvme_le16(completion.sq_id)<<16;
		result[3]=(uint32_t)nvme_le16(completion.command_id)|
			(uint32_t)nvme_le16(completion.status)<<16;
		*version=nvme_read32(c,NVME_REG_VS);
	}
	mutex_unlock(&c->controller_lock);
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
	int r,disable_error=0;
	if(unlikely(!c))return EINVAL;
	/* Let removal flush dirty media while I/O is still admitted. */
	if((r=nvme_controller_quiesce(c))!=0){
		/* A busy disk remains published and must keep working. */
		if(!mutex_lock_uninterruptible(&c->controller_lock)){
			c->stopping=false;
			mutex_unlock(&c->controller_lock);
		}
		return r;
	}
	if((r=mutex_lock_uninterruptible(&c->controller_lock))!=0)return r;
	/* No namespace remains published, so close command admission now. */
	c->stopping=true;
	if(c->bar&&c->enabled){
		disable_error=nvme_disable(c);
		if(!nvme_controller_release_allowed(c->enabled,disable_error)){
			mutex_unlock(&c->controller_lock);
			return disable_error;
		}
		c->enabled=false;
	}
	if(c->bar)nvme_mask_irq(c,true);
	/* RDY is clear and namespaces are unpublished: release DMA ownership. */
	for(unsigned i=0;i<c->namespace_count;i++)if(c->namespaces[i]){
		free(c->namespaces[i]);
		c->namespaces[i]=NULL;
	}
	c->namespace_count=0;
	if(c->data_buffer)dma_free_coherent(c->dma_device,NVME_BOUNCE_SIZE,c->data_buffer,c->data_dma);
	if(c->namespace_buffer)dma_free_coherent(c->dma_device,NVME_PAGE_SIZE,c->namespace_buffer,c->namespace_dma);
	if(c->identify_buffer)dma_free_coherent(c->dma_device,NVME_PAGE_SIZE,c->identify_buffer,c->identify_dma);
	nvme_queue_release(&c->io);
	nvme_queue_release(&c->admin);
	c->data_buffer=NULL,c->namespace_buffer=NULL,c->identify_buffer=NULL;
	c->stopping=false;
	mutex_unlock(&c->controller_lock);
	return disable_error;
}
