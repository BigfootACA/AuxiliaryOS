/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"exec.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/dma.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<platform.h>

void adreno_barrier(void){
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	mem_barrier();
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
}
int adreno_mem_alloc(device*dev,adreno_mem*mem,size_t size){
	if(!mem||!size)return EINVAL;
	*mem=(adreno_mem){.dev=dev,.size=size};
	mem->cpu=dma_alloc_coherent(dev,size,&mem->iova);
	if(!mem->cpu){*mem=(adreno_mem){0};return errno?:ENOMEM;}
	mem->cpu_coherent=dma_coherent_is_cpu_coherent(dev,mem->cpu);
	if(!mem->cpu_coherent){
		int error=dma_free_coherent_checked(dev,size,mem->cpu,mem->iova);
		if(!error)*mem=(adreno_mem){0};
		return error?:ENOTSUP;
	}
	return 0;
}
static int publish(adreno_exec*exec,const adreno_mem*mem,size_t offset,size_t size){
	if(!mem||!mem->cpu||offset>mem->size||size>mem->size-offset||
		mem->iova>UINT64_MAX-offset)return EINVAL;
	bool synced=size&&!mem->cpu_coherent;
	if(synced){
		if(!dma_is_coherent_allocation(mem->dev,mem->iova+offset,size))return EINVAL;
		dma_sync_single_for_device(mem->dev,mem->iova+offset,size,DMA_TO_DEVICE);
	}
	if(exec->config->ops->published)
		exec->config->ops->published(exec->config->context,mem,offset,size,synced);
	return 0;
}
static unsigned parity(uint32_t value){
	value^=value>>16,value^=value>>8,value^=value>>4;
	return (0x9669U>>(value&15U))&1U;
}
uint32_t adreno_pkt4(uint32_t reg,unsigned words){
	return 0x40000000U|words|(parity(words)<<7)|((reg&0x3ffffU)<<8)|(parity(reg)<<27);
}
uint32_t adreno_pkt7(unsigned opcode,unsigned words){
	return 0x70000000U|words|(parity(words)<<15)|((opcode&0x7fU)<<16)|(parity(opcode)<<23);
}
static volatile uint8_t*reg_address(adreno_exec*exec,uint32_t reg){
	uint64_t offset=(uint64_t)reg*4U;
	if(!exec||!exec->config)return NULL;
	for(unsigned i=0;i<exec->config->mmio_count;i++){
		const adreno_mmio*range=&exec->config->mmio[i];
		if(offset<range->offset||offset-range->offset>range->size||
			range->size-(size_t)(offset-range->offset)<4U)continue;
		return range->base?range->base+offset-range->offset:NULL;
	}
	return NULL;
}
int adreno_read(adreno_exec*exec,uint32_t reg,uint32_t*out){
	volatile uint8_t*address=reg_address(exec,reg);
	if(!address||!out)return ERANGE;
	*out=mmio_read32((void*)address);
	adreno_barrier();
	if(exec->config->ops->read)exec->config->ops->read(exec->config->context,reg,*out);
	return 0;
}
int adreno_write(adreno_exec*exec,uint32_t reg,uint32_t value){
	volatile uint8_t*address=reg_address(exec,reg);
	if(!address)return ERANGE;
	adreno_barrier();
	mmio_write32((void*)address,value);
	if(exec->config->ops->written)exec->config->ops->written(exec->config->context,reg,value);
	return 0;
}
int adreno_write64(adreno_exec*exec,uint32_t reg,uint64_t value){
	int error=adreno_write(exec,reg,(uint32_t)value);
	return error?:adreno_write(exec,reg+1U,(uint32_t)(value>>32));
}
uint64_t adreno_now(adreno_exec*exec){
	return exec->config->ops->now?exec->config->ops->now(exec->config->context):timer_read_milliseconds();
}
/* Re-check period of a sleeping waiter: bounds a fence IRQ that never latched. */
#define ADRENO_FENCE_RECHECK_MS 2U
#define ADRENO_GMU_IDLE_MS 100U
static int lock_exec(adreno_exec*exec);
static int shutdown(adreno_exec*exec,bool force);
/*
 * Stop every interrupt source: the handlers leave a failed GPU alone, so a
 * level-triggered line would storm. Ring lock held, GPU powered. The GMU ones
 * can be written with the graphics domain off.
 */
/* A source left unmasked may storm: say so, once. */
static void mask_reg(adreno_exec*exec,uint32_t reg,uint32_t value){
	static bool told;
	if(adreno_write(exec,reg,value)&&!__atomic_exchange_n(&told,true,__ATOMIC_RELAXED))
		log_error("cannot mask the interrupts at register %#x",reg);
}
static void mask_gmu_irqs(adreno_exec*exec){
	if(exec->config->info->backend->gmu_stop){
		mask_reg(exec,AD_GMU_INTR_MASK,UINT32_MAX);
		mask_reg(exec,AD_GMU_AO_MASK,UINT32_MAX);
	}else{
		/* Without a GMU these may be outside the mapping. */
		(void)adreno_write(exec,AD_GMU_INTR_MASK,UINT32_MAX);
		(void)adreno_write(exec,AD_GMU_AO_MASK,UINT32_MAX);
	}
}
static void mask_irqs(adreno_exec*exec){
	mask_reg(exec,exec->config->info->backend->int_mask,0U);
	mask_gmu_irqs(exec);
}
static void gmu_idle_work(work_struct*work){
	adreno_exec*exec=container_of_work(to_delayed_work(work),adreno_exec,idle_work.work);
	uint64_t seq=__atomic_load_n(&exec->activity_seq,__ATOMIC_ACQUIRE);
	if(lock_exec(exec))return;
	if(exec->gmu_active&&__atomic_load_n(&exec->activity_seq,__ATOMIC_ACQUIRE)==seq&&
		exec->state==ADRENO_EXEC_RUNNING&&exec->power_on&&
		!__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){
		int idle=adreno_gmu_active(exec,false);
		if(!idle)exec->gmu_active=false;
		else{
			log_err("adreno: deferred GMU idle failed: %s",strerror(idle));
			uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
			mask_gmu_irqs(exec);
			__atomic_store_n(&exec->irq_error,idle,__ATOMIC_RELEASE);
			spinlock_unlock_irqrestore(&exec->ring_lock,flags);
			(void)shutdown(exec,true);
			adreno_exec_report_fault(exec);
		}
	}
	mutex_unlock(&exec->lock);
}
static void fence_sleep(adreno_exec*exec,uint64_t ms){
	if(exec->config->ops->sleep)exec->config->ops->sleep(exec->config->context,&exec->fence_wait,ms);
	else if(wait_queue_wait_timeout(&exec->fence_wait,ms))task_yield_if_safe();
}
/*
 * Sleep with the completion check and the enqueue under one ring_lock hold:
 * the IRQ handler publishes under that lock and wakes after, so a fence that
 * lands after the check finds the waiter queued. Returns with the lock held.
 */
static void fence_sleep_locked(adreno_exec*exec,uintn_t*flags,uint64_t ms){
	if(!exec->config->ops->sleep&&
		wait_queue_wait_guarded_irqsave_timeout(&exec->fence_wait,&exec->ring_lock,flags,ms)==0)return;
	if(exec->config->ops->sleep){
		spinlock_unlock_irqrestore(&exec->ring_lock,*flags);
		exec->config->ops->sleep(exec->config->context,&exec->fence_wait,ms);
	}else{
		spinlock_unlock_irqrestore(&exec->ring_lock,*flags);
		task_yield_if_safe();
	}
	*flags=spinlock_lock_irqsave(&exec->ring_lock);
}
void adreno_progress(adreno_exec*exec){
	if(exec->config->ops->progress)exec->config->ops->progress(exec->config->context);
	else task_yield_if_safe();
}
int adreno_poll(adreno_exec*exec,uint32_t reg,uint32_t mask,uint32_t wanted,unsigned ms){
	uint64_t start=adreno_now(exec);
	uint32_t value;
	unsigned spins=0;
	int error;
	do{
		if((error=adreno_read(exec,reg,&value))!=0)return error;
		if((value&mask)==wanted)return 0;
		/* a register that stays wrong a while is not worth a core: sleep a tick */
		if(spins<16U)spins++,adreno_progress(exec);
		else if(__atomic_load_n(&exec->irq_wake,__ATOMIC_ACQUIRE))fence_sleep(exec,1U);
		else adreno_progress(exec);
	}while(adreno_now(exec)-start<ms);
	log_error("register %#x timed out: %#x & %#x != %#x",reg,value,mask,wanted);
	return ETIMEDOUT;
}
bool adreno_memory_valid(const adreno_mem*mem,size_t minimum,unsigned alignment,bool address32){
	return mem->cpu&&mem->size>=minimum&&!(mem->iova&(alignment-1U))&&
		mem->iova<=UINT64_MAX-mem->size&&(!address32||mem->iova+mem->size<=UINT64_C(0x100000000));
}
int adreno_exec_init(adreno_exec*exec,const adreno_exec_config*cfg){
	const adreno_backend*backend;
	int error;
	if(!exec||!cfg||!cfg->info||!(backend=cfg->info->backend)||
		!backend->validate||!backend->packet||!backend->cp_start||!backend->idle||!backend->fence||
		(backend->required_count&&!backend->required)||
		!cfg->ops||!cfg->ops->power||!cfg->ops->secure_init||
		!cfg->ops->zap||!cfg->ops->reset||!cfg->ops->release||!cfg->firmware||
		!cfg->firmware_size||!cfg->mmio_count||cfg->mmio_count>ARRAY_SIZE(cfg->mmio))return EINVAL;
	if((error=backend->validate(cfg)))return error;
	if(cfg->hwcg&&!cfg->info->hwcg_data)return ENOTSUP;
	if(cfg->fixed_gx&&(cfg->info->gmu!=ADRENO_GMU_LEGACY||cfg->fixed_gx>=cfg->gx_count))return EINVAL;
	if(!adreno_memory_valid(&cfg->ring,32768U,4096U,false)||cfg->ring.size!=32768U||
		!adreno_memory_valid(&cfg->memstore,4096U,4096U,false))return ERANGE;
	memzero(exec,sizeof(*exec));
	exec->config=cfg;
	mutex_init(&exec->lock,"adreno-exec");
	spinlock_init(&exec->ring_lock);
	exec->fence_wait=(wait_queue)wait_queue_initiator("adreno-fence");
	INIT_DELAYED_WORK(&exec->idle_work,gmu_idle_work);
	for(unsigned i=0;i<backend->required_count;i++)
		if(!reg_address(exec,backend->required[i]))return ERANGE;
	return 0;
}
int adreno_ring_idle(adreno_exec*exec){
	return exec->config->info->backend->idle(exec);
}
int adreno_ring_publish(adreno_exec*exec,const uint32_t*words,unsigned count){
	uint32_t rptr,start=exec->wptr;
	uint32_t tail[ADRENO_FLUSH_WORDS];
	const adreno_backend*backend=exec->config->info->backend;
	unsigned size=(unsigned)(exec->config->ring.size/4U);
	unsigned extra=backend->flush?backend->flush(exec,tail):0U;
	if(extra>ARRAY_SIZE(tail)||count>size-1U-extra)return EINVAL;
	unsigned total=count+extra;
	int error=backend->get_rptr?backend->get_rptr(exec,&rptr):adreno_read(exec,backend->rptr,&rptr);
	if(error)return error;
	if(rptr>=size)return EPROTO;
	if(total>(rptr+size-exec->wptr-1U)%size)return EBUSY;
	for(unsigned i=0;i<total;i++){
		((volatile uint32_t*)exec->config->ring.cpu)[exec->wptr]=i<count?words[i]:tail[i-count];
		exec->wptr=(exec->wptr+1U)%size;
	}
	unsigned first=MIN(total,size-start);
	if((error=publish(exec,&exec->config->ring,start*4U,first*4U)))return error;
	if(total>first&&(error=publish(exec,&exec->config->ring,0U,(total-first)*4U)))return error;
	adreno_barrier();
	error=backend->write_wptr?backend->write_wptr(exec,exec->wptr):adreno_write(exec,backend->wptr,exec->wptr);
	adreno_barrier();
	if(error)exec->state=ADRENO_EXEC_FAULT;
	return error;
}
int adreno_gmu_start(adreno_exec*exec){
	const adreno_backend*backend=exec->config->info->backend;
	return backend->gmu_start?backend->gmu_start(exec):0;
}
int adreno_gmu_stop(adreno_exec*exec,bool force){
	const adreno_backend*backend=exec->config->info->backend;
	return backend->gmu_stop?backend->gmu_stop(exec,force):0;
}
int adreno_oob(adreno_exec*exec,bool on){
	const adreno_backend*backend=exec->config->info->backend;
	return backend->oob?backend->oob(exec,on):0;
}
int adreno_gmu_active(adreno_exec*exec,bool active){
	if(!exec||!exec->config)return EINVAL;
	const adreno_backend*backend=exec->config->info->backend;
	return backend->active?backend->active(exec,active):0;
}
static int lock_exec(adreno_exec*exec){
	return mutex_lock_uninterruptible_timeout(&exec->lock,2000U);
}
static int start(adreno_exec*exec){
	const adreno_exec_config*cfg;
	const adreno_backend*backend;
	const char*stage="power";
	int error;
	if(!exec||!(cfg=exec->config))return EINVAL;
	backend=cfg->info->backend;
	if(exec->state!=ADRENO_EXEC_OFF&&exec->state!=ADRENO_EXEC_STOPPED)return EBUSY;
	if((error=cfg->ops->power(cfg->context,true))!=0){
		exec->state=ADRENO_EXEC_STOPPED;
		return error;
	}
	exec->start_fault=0U;
	exec->power_on=true;
	if(!backend->secure_after_oob&&(error=cfg->ops->secure_init(cfg->context))!=0){
		stage="secure init";goto fail;
	}
	exec->active_gx=0U,exec->active_bw=0U;
	if((error=adreno_gmu_start(exec))!=0){stage="gmu start";goto fail;}
	exec->state=ADRENO_EXEC_GMU;
	if((error=adreno_oob(exec,true))!=0){stage="oob";goto fail;}
	if(backend->secure_after_oob&&(error=cfg->ops->secure_init(cfg->context))!=0){
		stage="secure init";goto fail;
	}
	exec->wptr=0;
	exec->fault_count=0;
	exec->fault_ring_count=0,exec->fault_ib_count=0,exec->fault_checkpoint=0,exec->fault_memstore=0;
	memzero(cfg->memstore.cpu,cfg->memstore.size);
	if((error=publish(exec,&cfg->memstore,0U,cfg->memstore.size))!=0){
		stage="memstore publish";goto fail;
	}
	if((error=cfg->info->backend->cp_start(exec))!=0){stage="cp start";goto fail;}
	if(cfg->info->backend->hwcg&&(error=cfg->info->backend->hwcg(exec))!=0){stage="hwcg";goto fail;}
	if((error=adreno_oob(exec,false))!=0){stage="oob off";goto fail;}
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	if(exec->start_fault)stage="interrupt",error=EIO;
	else{
		__atomic_store_n(&exec->irq_error,0U,__ATOMIC_RELEASE);
		exec->state=ADRENO_EXEC_RUNNING;
	}
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	if(!error)return 0;
fail:
	log_err("adreno: start failed in %s: %s IRQ %#x wptr retries %u timeouts %u",
		stage,strerror(error),exec->start_fault,exec->wptr_retries,exec->wptr_timeouts);
	int cleanup=shutdown(exec,true);
	if(cleanup)log_error("adreno: cleanup after %s failed: %s power_on=%u",
		stage,strerror(cleanup),(unsigned)exec->power_on);
	return error;
}
static int submit(adreno_exec*exec,const uint32_t*words,unsigned count,uint32_t*fence,
	const adreno_mem*ib,unsigned ib_words,unsigned ib_buffers){
	uint32_t buffer[ADRENO_BEGIN_WORDS+248U+ADRENO_FENCE_WORDS],next;
	uintn_t flags;
	int error;
	if(!exec||!words||!count||count>248U||!fence)return EINVAL;
	flags=spinlock_lock_irqsave(&exec->ring_lock);
	if(exec->state!=ADRENO_EXEC_RUNNING||__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){error=EIO;goto out;}
	if(exec->submitted==UINT32_MAX){error=EOVERFLOW;goto out;}
	next=exec->submitted+1U;
	const adreno_backend*backend=exec->config->info->backend;
	unsigned prefix=backend->begin?backend->begin(exec,buffer):0U;
	if(prefix>ADRENO_BEGIN_WORDS){error=E2BIG;goto out;}
	memcpy(buffer+prefix,words,count*4U);
	count+=prefix;
	count+=exec->config->info->backend->fence(exec,buffer+count,next);
	{
		uint32_t old_wptr=exec->wptr;
		exec->active_ib=ib,exec->active_ib_words=ib_words,exec->active_ib_buffers=ib_buffers;
		exec->submitted=next;
		error=adreno_ring_publish(exec,buffer,count);
		if(error)exec->submitted--,exec->wptr=old_wptr;
		else *fence=next;
	}
out:
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	return error;
}
int adreno_exec_nop(adreno_exec*exec,uint32_t*fence){
	if(!exec||!exec->config)return EINVAL;
	uint32_t words[]={exec->config->info->backend->packet(AD_CP_NOP,1U),0U};
	return adreno_exec_submit(exec,words,ARRAY_SIZE(words),fence);
}
/* ring_lock pins active_ib and serializes the first fault. */
static void capture_memory(adreno_exec*exec){
	const adreno_mem*mem=&exec->config->memstore,*ring=&exec->config->ring;
	adreno_barrier();
	if(mem->cpu&&mem->size>=4U)exec->fault_memstore=*(volatile uint32_t*)mem->cpu;
	if(mem->cpu&&mem->size>=ADRENO_CHECKPOINT_OFFSET+4U)
		exec->fault_checkpoint=*(volatile uint32_t*)((uint8_t*)mem->cpu+ADRENO_CHECKPOINT_OFFSET);
	for(unsigned i=0;i<exec->fault_count;i++)if(exec->fault_regs[i].reg==exec->config->info->backend->rptr){
		unsigned size=ring->size/4U,rptr=exec->fault_regs[i].value;
		if(!ring->cpu||size<ARRAY_SIZE(exec->fault_ring)||rptr>=size)break;
		unsigned first=(rptr+size-8U)%size;
		exec->fault_ring_iova=ring->iova+first*4U;
		exec->fault_ring_base=ring->iova,exec->fault_ring_size=ring->size;
		exec->fault_ring_count=ARRAY_SIZE(exec->fault_ring);
		for(unsigned n=0;n<exec->fault_ring_count;n++)
			exec->fault_ring[n]=((volatile uint32_t*)ring->cpu)[(first+n)%size];
		break;
	}
	if(exec->active_ib){
		mem=exec->active_ib;
		exec->fault_ib_iova=mem->iova,exec->fault_ib_words=exec->active_ib_words;
		exec->fault_ib_buffers=exec->active_ib_buffers;
		exec->fault_ib_count=MIN(exec->active_ib_words,ARRAY_SIZE(exec->fault_ib));
		for(unsigned i=0;i<exec->fault_ib_count;i++)
			exec->fault_ib[i]=((volatile uint32_t*)mem->cpu)[i];
	}
}
void adreno_exec_report_fault(adreno_exec*exec){
	if(!exec||!__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return;
	for(unsigned i=0;i<exec->fault_count;i++)
		log_err("Adreno IRQ register %#x = %#x",exec->fault_regs[i].reg,exec->fault_regs[i].value);
	log_err("Adreno checkpoint completed %#x",exec->fault_checkpoint);
	for(unsigned i=0;i<exec->fault_ring_count;i++){
		uint64_t base=exec->fault_ring_base;
		uint64_t offset=(exec->fault_ring_iova-base+i*4U)%exec->fault_ring_size;
		log_err("Adreno IRQ ring %#"FMT_H64" = %#x",base+offset,exec->fault_ring[i]);
	}
	if(exec->fault_ib_count)log_err("Adreno fault IB %#"FMT_H64" dwords %u dump %u buffers %u",
		exec->fault_ib_iova,exec->fault_ib_words,exec->fault_ib_count,exec->fault_ib_buffers);
	for(unsigned i=0;i<exec->fault_ib_count;i++){
		log_err("Adreno fault PM4 %#"FMT_H64" = %#x",exec->fault_ib_iova+i*4U,exec->fault_ib[i]);
		if(!(i&15U))task_yield_if_safe();
	}
}
/*
 * A memstore fence beyond what was submitted is not a record to trust: keep
 * what the GPU saw, and fail the waiters. Ring lock held.
 */
static void bad_fence(adreno_exec*exec,bool captured){
	mask_irqs(exec);
	if(!captured)capture_memory(exec);
	__atomic_store_n(&exec->irq_error,EPROTO,__ATOMIC_RELEASE);
}
/*
 * The memstore fence is the record; the fence IRQ only says to look. Returns
 * whether it had news, a fence beyond what was submitted included. Ring lock held.
 */
static bool fence_look(adreno_exec*exec,bool captured,uint32_t*done){
	adreno_barrier();
	*done=__atomic_load_n((volatile uint32_t*)exec->config->memstore.cpu,__ATOMIC_ACQUIRE);
	adreno_barrier();
	if(*done>exec->submitted){
		bad_fence(exec,captured);
		return true;
	}
	if(*done<=__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE))return false;
	__atomic_store_n(&exec->completed,*done,__ATOMIC_RELEASE);
	return true;
}
bool adreno_exec_irq(adreno_exec*exec){
	uint32_t status=0,record=0,done=0,submitted=0;
	bool handled=false,bad=false,first_fault=false;
	uintn_t flags;
	if(!exec||!exec->config)return false;
	const adreno_backend*backend=exec->config->info->backend;
	flags=spinlock_lock_irqsave(&exec->ring_lock);
	/* start() does not get to its own check of the GPU while the line stays up. */
	if(exec->state==ADRENO_EXEC_GMU&&exec->power_on&&!adreno_read(exec,backend->int_status,&status)&&
		status&backend->irq_fault){
		mask_irqs(exec);
		exec->start_fault=status;
		handled=true;
		goto out;
	}
	if(exec->state!=ADRENO_EXEC_RUNNING||!exec->power_on||
		__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)||
		adreno_read(exec,backend->int_status,&status))goto out;
	/* Gen8 raises the line and reads as an empty status: what the CP keeps of its faults tells one from a fence. */
	if(!status&&backend->fault_record&&!adreno_read(exec,backend->fault_record,&record))record&=~exec->fault_seen;
	else record=0;
	if(!status&&!record){
		handled=fence_look(exec,false,&done);
		submitted=exec->submitted,bad=done>submitted;
		goto out;
	}
	if(record||status&backend->irq_fault){
		exec->fault_regs[0]=record?(adreno_reg){.reg=backend->fault_record,.value=record}:
			(adreno_reg){.reg=backend->int_status,.value=status};
		exec->fault_count=1U;
		if(backend->capture_fault)backend->capture_fault(exec,status);
		else{
			uint32_t rptr;
			if(!adreno_read(exec,backend->rptr,&rptr))
				exec->fault_regs[exec->fault_count++]=(adreno_reg){.reg=backend->rptr,.value=rptr};
		}
		capture_memory(exec);
		mask_irqs(exec);
		first_fault=true;
	}
	if(status)(void)adreno_write(exec,backend->int_clear,status);
	if(record||status&backend->irq_fence){
		(void)fence_look(exec,first_fault,&done);
		submitted=exec->submitted,bad=done>submitted;
	}
	if(first_fault)__atomic_store_n(&exec->irq_error,status?:record,__ATOMIC_RELEASE);
	handled=true;
out:
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	if(first_fault)log_err("adreno: fault IRQ %#x, CP record %#x, fence %u/%u",
		status,record,exec->completed,exec->submitted);
	if(bad)log_err("adreno: fence IRQ %#x returned %u beyond submitted %u",status,done,submitted);
	if(handled)(void)wait_queue_wake_all(&exec->fence_wait);
	return handled;
}
bool adreno_exec_gmu_irq(adreno_exec*exec,bool hfi){
	uint32_t status,faults=hfi?BIT(23):(BIT(0)|BIT(3)|BIT(5));
	bool handled=false;
	if(!exec||!exec->config)return false;
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	if(!exec->power_on||exec->state==ADRENO_EXEC_FAULT)goto out;
	if(exec->state!=ADRENO_EXEC_RUNNING){
		if(adreno_read(exec,hfi?AD_GMU_INTR_INFO:AD_GMU_AO_STATUS,&status)||!(status&faults))goto out;
		mask_gmu_irqs(exec);
		exec->start_fault=status;
		handled=true;
		goto out;
	}
	if(__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){handled=true;goto out;}
	if(adreno_read(exec,hfi?AD_GMU_INTR_INFO:AD_GMU_AO_STATUS,&status)||!status)goto out;
	(void)adreno_write(exec,hfi?AD_GMU_INTR_CLR:AD_GMU_AO_CLR,status);
	if(status&faults){
		exec->fault_regs[0]=(adreno_reg){.reg=hfi?AD_GMU_INTR_INFO:AD_GMU_AO_STATUS,.value=status};
		exec->fault_count=1U;
		capture_memory(exec);
		mask_irqs(exec);
		__atomic_store_n(&exec->irq_error,EIO,__ATOMIC_RELEASE);
	}
	handled=true;
out:
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	if(handled)(void)wait_queue_wake_all(&exec->fence_wait);
	return handled;
}
/* Where the ring stood when a fence wait gave up. */
typedef struct timeout_sample{
	uint32_t memstore,rptr,wptr,rbbm,irq;
}timeout_sample;
/* Read only; the caller holds ring_lock with the GPU powered, so no shutdown can cut it off. */
static void timeout_state(adreno_exec*exec,timeout_sample*sample){
	const adreno_backend*backend=exec->config->info->backend;
	const adreno_mem*mem=&exec->config->memstore;
	adreno_barrier();
	if(mem->cpu&&mem->size>=4U)sample->memstore=*(volatile uint32_t*)mem->cpu;
	(void)adreno_read(exec,backend->rptr,&sample->rptr);
	(void)adreno_read(exec,backend->wptr,&sample->wptr);
	(void)adreno_read(exec,AD_RBBM_STATUS,&sample->rbbm);
	(void)adreno_read(exec,backend->int_status,&sample->irq);
}
/* After a kexec the first fences can retire without an IRQ, so a waiter looks for itself. */
static void poll_fence(adreno_exec*exec){
	uint32_t done=0,submitted=0;
	bool bad=false;
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	if(exec->state!=ADRENO_EXEC_RUNNING||__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))goto out;
	(void)fence_look(exec,false,&done);
	submitted=exec->submitted,bad=done>submitted;
out:
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	if(bad)log_err("adreno: memstore fence %u beyond submitted %u",done,submitted);
}

/* No IRQ told of the fence, which cost the waiter up to a re-check period. */
static void fence_missed(adreno_exec*exec){
	unsigned missed=__atomic_add_fetch(&exec->fence_missed,1U,__ATOMIC_RELAXED);
	if(!(missed&(missed-1U)))log_warn("adreno: %u fences found without an interrupt",missed);
}

static int wait(adreno_exec*exec,uint32_t fence,unsigned timeout){
	uint64_t start;
	bool waited=false;
	if(!exec||!fence||fence>exec->submitted)return EINVAL;
	start=adreno_now(exec);
	do{
		bool sleeps=__atomic_load_n(&exec->irq_wake,__ATOMIC_ACQUIRE);
		if(fence<=exec->failed_through||__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return EIO;
		bool told=!waited||__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE)>=fence;
		(void)adreno_exec_irq(exec);
		poll_fence(exec);
		if(__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return EIO;
		if(__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE)>=fence){
			adreno_barrier();
			if(!told)fence_missed(exec);
			return 0;
		}
		if(sleeps){
			waited=true;
			uint64_t spent=adreno_now(exec)-start,left=spent<timeout?timeout-spent:1U;
			uintn_t slept=spinlock_lock_irqsave(&exec->ring_lock);
			/* decided under the lock the handler publishes under: no wake slips past */
			if(!__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)&&
				__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE)<fence)
				fence_sleep_locked(exec,&slept,MIN(left,(uint64_t)ADRENO_FENCE_RECHECK_MS));
			spinlock_unlock_irqrestore(&exec->ring_lock,slept);
		}else adreno_progress(exec);
	}while(adreno_now(exec)-start<timeout);
	/* the fence may have retired during the last sleep: look once more before calling it a hang */
	bool told=!waited||__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE)>=fence;
	(void)adreno_exec_irq(exec);
	poll_fence(exec);
	if(__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return EIO;
	if(__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE)>=fence){
		adreno_barrier();
		if(!told)fence_missed(exec);
		return 0;
	}
	timeout_sample sample={UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX};
	bool sampled=false;
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	if(!__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){
		if(exec->state==ADRENO_EXEC_RUNNING&&exec->power_on){
			timeout_state(exec,&sample);
			mask_irqs(exec);
			sampled=true;
		}
		capture_memory(exec);
		__atomic_store_n(&exec->irq_error,ETIMEDOUT,__ATOMIC_RELEASE);
	}
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	/* Logging is synchronous: not under the ring lock. */
	if(sampled)log_error("fence %u wait timed out: submitted %u completed %u failed_through %u memstore %u "
		"sw wptr %u CP_RB_RPTR %u CP_RB_WPTR %u RBBM_STATUS %#x RBBM_INT_STATUS %#x",
		fence,exec->submitted,__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE),exec->failed_through,
		sample.memstore,exec->wptr,sample.rptr,sample.wptr,sample.rbbm,sample.irq);
	return ETIMEDOUT;
}
static int shutdown(adreno_exec*exec,bool force){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if(!exec->power_on){exec->state=ADRENO_EXEC_STOPPED;return 0;}
	if(!force&&(error=adreno_ring_idle(exec))!=0)return error;
	if(force)exec->failed_through=exec->submitted;
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	/* Stopping the GMU masks the GPU, once it knows that the graphics domain is on. */
	if(exec->config->info->backend->gmu_stop)mask_gmu_irqs(exec);
	else mask_irqs(exec);
	exec->state=ADRENO_EXEC_FAULT;
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	int gmu_error=adreno_gmu_stop(exec,force);
	if(gmu_error&&!force)return gmu_error;
	if((error=exec->config->ops->power(exec->config->context,false))!=0)return gmu_error?:error;
	exec->power_on=false,exec->state=ADRENO_EXEC_STOPPED;
	exec->gmu_active=false;
	__atomic_add_fetch(&exec->activity_seq,1U,__ATOMIC_ACQ_REL);
	__atomic_store_n(&exec->retired,exec->submitted,__ATOMIC_RELEASE);
	return gmu_error;
}
static int recover(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if(exec->power_on){
		if((error=shutdown(exec,true))!=0)return error;
	}else if(exec->state!=ADRENO_EXEC_STOPPED||
		!__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return EINVAL;
	exec->recoveries++;
	return start(exec);
}
static int zap_release(adreno_exec*exec){
	int error;
	if(exec->power_on)return EBUSY;
	if(!exec->zap_on)return 0;
	error=exec->config->ops->zap(exec->config->context,false);
	if(!error)exec->zap_on=false;
	return error;
}
int adreno_exec_zap_release(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if((error=lock_exec(exec)))return error;
	error=zap_release(exec);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_handoff(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if(!exec->config->emulated)cancel_delayed_work_sync(&exec->idle_work);
	if((error=lock_exec(exec)))return error;
	error=shutdown(exec,false);
	if(!error)error=zap_release(exec);
	if(!error)error=exec->config->ops->release(exec->config->context);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_start(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if((error=lock_exec(exec)))return error;
	error=start(exec);
	mutex_unlock(&exec->lock);
	return error;
}
static int stop(adreno_exec*exec,bool force){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if(!exec->config->emulated)cancel_delayed_work_sync(&exec->idle_work);
	if((error=lock_exec(exec)))return error;
	error=shutdown(exec,force);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_stop(adreno_exec*exec){return stop(exec,false);}
int adreno_exec_abort(adreno_exec*exec){return stop(exec,true);}
int adreno_exec_recover(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if(!exec->config->emulated)cancel_delayed_work_sync(&exec->idle_work);
	if((error=lock_exec(exec)))return error;
	error=recover(exec);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_submit(adreno_exec*exec,const uint32_t*words,unsigned count,uint32_t*fence){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if((error=lock_exec(exec)))return error;
	error=submit(exec,words,count,fence,NULL,0U,0U);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_wait(adreno_exec*exec,uint32_t fence,unsigned timeout){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if((error=lock_exec(exec)))return error;
	error=wait(exec,fence,timeout);
	mutex_unlock(&exec->lock);
	return error;
}
static int drain(adreno_exec*exec){
	if(!exec->power_on)return 0;
	(void)adreno_exec_irq(exec);
	if(__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return EIO;
	if(__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE)<exec->submitted)return EBUSY;
	int error=adreno_ring_idle(exec);
	if(!error){
		adreno_barrier();
		__atomic_store_n(&exec->retired,exec->submitted,__ATOMIC_RELEASE);
	}
	return error;
}
int adreno_exec_drain(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if((error=lock_exec(exec)))return error;
	error=drain(exec);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_blit(adreno_exec*exec,const adreno_2d_op*op,uint32_t*fence){
	uint32_t words[128];
	unsigned count;
	if(!exec||!exec->config)return EINVAL;
	if(!exec->config->info->backend->emit_2d)return ENOTSUP;
	int error=exec->config->info->backend->emit_2d(exec,op,words,ARRAY_SIZE(words),&count);
	return error?:adreno_exec_submit(exec,words,count,fence);
}
int adreno_exec_blit_wait(adreno_exec*exec,const adreno_2d_op*op,unsigned timeout){
	uint32_t words[128],fence;
	unsigned count;
	int error;
	if(!exec||!exec->config)return EINVAL;
	if(!exec->config->info->backend->emit_2d)return ENOTSUP;
	if((error=exec->config->info->backend->emit_2d(exec,op,words,ARRAY_SIZE(words),&count)))return error;
	if((error=lock_exec(exec)))return error;
	error=submit(exec,words,count,&fence,NULL,0U,0U);
	if(!error)error=wait(exec,fence,timeout);
	if(error&&(exec->state==ADRENO_EXEC_FAULT||
		__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)))(void)shutdown(exec,true);
	mutex_unlock(&exec->lock);
	return error;
}

int adreno_exec_indirect_wait(adreno_exec*exec,const adreno_mem*commands,unsigned count,unsigned timeout){
	return adreno_exec_indirects_wait(exec,commands,&count,1,timeout);
}

int adreno_exec_indirects_wait(adreno_exec*exec,const adreno_mem*commands,
	const unsigned*ends,unsigned buffers,unsigned timeout){
	return adreno_exec_indirects_timed(exec,commands,ends,buffers,timeout,NULL);
}

static uint64_t elapsed(uint64_t*stamp){
	uint64_t ticks=timer_read_tick(),frequency=timer_read_freq();
	uint64_t now=ticks/frequency*1000000U+(ticks%frequency)*1000000U/frequency;
	uint64_t us=now-*stamp;
	*stamp=now;
	return us;
}

int adreno_exec_indirects_timed(adreno_exec*exec,const adreno_mem*commands,
	const unsigned*ends,unsigned buffers,unsigned timeout,adreno_exec_timing*timing){
	return adreno_exec_indirects_fenced(exec,commands,ends,buffers,timeout,timing,NULL);
}

int adreno_exec_indirects_fenced(adreno_exec*exec,const adreno_mem*commands,
	const unsigned*ends,unsigned buffers,unsigned timeout,adreno_exec_timing*timing,uint32_t*sequence){
	uint32_t fence=0,words[64];
	unsigned start=0;
	uint64_t stamp=0;
	const char*stage="gmu-wake";
	bool gmu_failed;
	int error;
	if(timing)*timing=(adreno_exec_timing){0};
	if(sequence)*sequence=0;
	if(!exec||!exec->config||!commands||!ends||!buffers||buffers>ARRAY_SIZE(words)/4U||
		!adreno_memory_valid(commands,(size_t)ends[buffers-1]*4U,4U,false))return EINVAL;
	for(unsigned i=0;i<buffers;i++){
		if(ends[i]<=start||ends[i]-start>0xfffffU)return EINVAL;
		uint64_t address=commands->iova+(uint64_t)start*4U;
		words[i*4]=exec->config->info->backend->packet(0x3fU,3U),words[i*4+1]=address;
		words[i*4+2]=address>>32,words[i*4+3]=ends[i]-start;
		start=ends[i];
	}
	if((error=publish(exec,commands,0U,(size_t)ends[buffers-1U]*4U)))return error;
	adreno_barrier();
	if(timing)(void)elapsed(&stamp);
	if((error=lock_exec(exec)))return error;
	if(timing)timing->lock_us=elapsed(&stamp);
	if(exec->state!=ADRENO_EXEC_RUNNING||
		__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){
		mutex_unlock(&exec->lock);
		return EIO;
	}
	bool defer_idle=!exec->config->emulated&&!exec->config->ops->sleep;
	if(defer_idle)__atomic_add_fetch(&exec->activity_seq,1U,__ATOMIC_ACQ_REL);
	if(defer_idle&&exec->gmu_active)error=0;
	else{
		error=adreno_gmu_active(exec,true);
		if(!error)exec->gmu_active=true;
	}
	gmu_failed=error!=0;
	if(timing){
		timing->wake_us=elapsed(&stamp);
		timing->gx=exec->active_gx,timing->bw=exec->active_bw;
		if(exec->active_gx<exec->config->gx_count)timing->khz=exec->config->gx[exec->active_gx].khz;
	}
	if(!error){
		stage="submit";error=submit(exec,words,buffers*4U,&fence,commands,ends[buffers-1U],buffers);
		if(sequence)*sequence=fence;
		if(timing)timing->submit_us=elapsed(&stamp);
	}
	if(!error){
		stage="fence";error=wait(exec,fence,timeout);
		if(!error){stage="dma-drain";error=drain(exec);}
		if(timing)timing->wait_us=elapsed(&stamp);
	}
	if(!gmu_failed&&exec->state==ADRENO_EXEC_RUNNING&&
		!__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){
		if(defer_idle){
			(void)mod_delayed_work(system_wq,&exec->idle_work,ADRENO_GMU_IDLE_MS);
			if(timing)timing->idle_us=elapsed(&stamp);
		}else{
			int idle=adreno_gmu_active(exec,false);
			if(idle)gmu_failed=true;
			else exec->gmu_active=false;
			if(timing)timing->idle_us=elapsed(&stamp);
			if(!error&&idle)stage="gmu-idle",error=idle;
		}
	}
	if(error)log_err("adreno: indirect %s: %s target %u fence %u/%u memstore %u "
		"IRQ %#x state %u power %u failed %u recoveries %u wptr %u retries %u timeouts %u",
		stage,strerror(error),fence,exec->completed,exec->submitted,
		exec->irq_error?exec->fault_memstore:*(volatile uint32_t*)exec->config->memstore.cpu,exec->irq_error,exec->state,
		exec->power_on,exec->failed_through,exec->recoveries,exec->wptr,exec->wptr_retries,exec->wptr_timeouts);
	if(error&&(gmu_failed||exec->state==ADRENO_EXEC_FAULT||__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)||
		(fence&&__atomic_load_n(&exec->retired,__ATOMIC_ACQUIRE)<fence))){
		log_err("adreno: fault shutdown begin");
		int stop_error=shutdown(exec,true);
		log_err("adreno: fault shutdown end: %s state %u power %u",
			strerror(stop_error),exec->state,exec->power_on);
		adreno_exec_report_fault(exec);
	}
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	exec->active_ib=NULL;
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	mutex_unlock(&exec->lock);
	return error;
}
