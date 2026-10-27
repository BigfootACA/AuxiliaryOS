/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"exec.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<platform.h>

void adreno_barrier(void){
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	mem_barrier();
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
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
	return 0;
}
int adreno_write(adreno_exec*exec,uint32_t reg,uint32_t value){
	volatile uint8_t*address=reg_address(exec,reg);
	if(!address)return ERANGE;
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
void adreno_progress(adreno_exec*exec){
	if(exec->config->ops->progress)exec->config->ops->progress(exec->config->context);
	else cpu_relax();
}
int adreno_poll(adreno_exec*exec,uint32_t reg,uint32_t mask,uint32_t wanted,unsigned ms){
	uint64_t start=adreno_now(exec);
	uint32_t value;
	int error;
	do{
		if((error=adreno_read(exec,reg,&value))!=0)return error;
		if((value&mask)==wanted)return 0;
		adreno_progress(exec);
	}while(adreno_now(exec)-start<ms);
	log_error("register %#x timed out: %#x & %#x != %#x",reg,value,mask,wanted);
	return ETIMEDOUT;
}
static bool memory_valid(const adreno_mem*mem,size_t minimum,unsigned alignment,bool address32){
	return mem->cpu&&mem->size>=minimum&&!(mem->iova&(alignment-1U))&&
		mem->iova<=UINT64_MAX-mem->size&&(!address32||mem->iova+mem->size<=UINT64_C(0x100000000));
}
int adreno_exec_init(adreno_exec*exec,const adreno_exec_config*cfg){
	if(!exec||!cfg||!cfg->ops||!cfg->ops->power||!cfg->ops->secure_init||
		!cfg->ops->zap||!cfg->ops->reset||!cfg->ops->release||!cfg->firmware||
		!cfg->firmware_size||!cfg->mmio_count||cfg->mmio_count>ARRAY_SIZE(cfg->mmio)||
		cfg->gx_count<2U||cfg->gx_count>16U||cfg->cx_count<2U||cfg->cx_count>4U||
		!cfg->bw_table||!cfg->bw_words||cfg->bw_words>255U||
		(cfg->gbif_count&&!cfg->gbif))return EINVAL;
	if(!memory_valid(&cfg->hfi,ADRENO_HFI_BUFFER_BYTES,4096U,true)||
		cfg->hfi.iova<0x60004000U||cfg->hfi.iova+cfg->hfi.size>0x80000000U||
		!memory_valid(&cfg->ring,32768U,4096U,false)||cfg->ring.size!=32768U||
		!memory_valid(&cfg->memstore,4096U,4096U,false)||
		!memory_valid(&cfg->pwrup,8192U,4096U,false)||
		!memory_valid(&cfg->sqe,4U,4096U,false)||!memory_valid(&cfg->aqe,4U,4096U,false)||
		!memory_valid(&cfg->log,4096U,4096U,true)||cfg->log.size>256U*4096U||
		cfg->log.iova<0x60004000U||cfg->log.iova+cfg->log.size>0x80000000U||
		!memory_valid(&cfg->icache,0xffc000U,4096U,true)||cfg->icache.iova!=0x4000U||
		!memory_valid(&cfg->dummy,16384U,4096U,true)||cfg->dummy.iova!=0x60000000U||
		!memory_valid(&cfg->debug,7U*4096U,4096U,true)||cfg->debug.iova!=0x60400000U)return ERANGE;
	memzero(exec,sizeof(*exec));
	exec->config=cfg;
	mutex_init(&exec->lock,"adreno-exec");
	spinlock_init(&exec->ring_lock);
	if(!reg_address(exec,AD_CP_SQE_CNTL)||!reg_address(exec,AD_GMU_AO_STATUS)||
		!reg_address(exec,AD_RSCC_BUSY))return ERANGE;
	return 0;
}
static int ring_idle(adreno_exec*exec){
	int error=adreno_poll(exec,AD_CP_RPTR,UINT32_MAX,exec->wptr,100U);
	if(!error)error=adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U);
	return error?:adreno_poll(exec,AD_RBBM_STATUS,~1U,0U,100U);
}
static int publish(adreno_exec*exec,const uint32_t*words,unsigned count){
	uint32_t rptr;
	unsigned size=(unsigned)(exec->config->ring.size/4U);
	int error=adreno_read(exec,AD_CP_RPTR,&rptr);
	if(error)return error;
	if(rptr>=size)return EPROTO;
	if(count>(rptr+size-exec->wptr-1U)%size)return EBUSY;
	for(unsigned i=0;i<count;i++){
		((volatile uint32_t*)exec->config->ring.cpu)[exec->wptr]=words[i];
		exec->wptr=(exec->wptr+1U)%size;
	}
	adreno_barrier();
	return adreno_write(exec,AD_CP_WPTR,exec->wptr);
}
static int cp_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	uint32_t init[]={adreno_pkt7(AD_CP_THREAD,1U),BIT(27),adreno_pkt7(AD_CP_ME_INIT,7U),
		BIT(0)|BIT(1)|BIT(3)|BIT(6)|BIT(8),3U,0x20000000U,2U,
		(uint32_t)cfg->pwrup.iova,(uint32_t)(cfg->pwrup.iova>>32),BIT(31)};
	uint32_t secure[]={adreno_pkt7(AD_CP_SECURE_MODE,1U),0U};
	int error;
	#define W(r,v) do{if((error=adreno_write(exec,r,v))!=0)return error;}while(0)
	W(AD_CP_APERTURE,0U);
	W(AD_GBIF_HALT,0U);
	W(AD_RBBM_GBIF_HALT,0U);
	if((error=adreno_a830_init(exec)))return error;
	if((error=adreno_write64(exec,AD_CP_SQE_BASE,cfg->sqe.iova))!=0)return error;
	if((error=adreno_write64(exec,AD_CP_AQE_BASE,cfg->aqe.iova))!=0)return error;
	if((error=adreno_write64(exec,AD_CP_RB_BASE,cfg->ring.iova))!=0)return error;
	W(AD_CP_RB_CNTL,12U|(2U<<8));
	if((error=adreno_write64(exec,AD_CP_RPTR_ADDR,cfg->memstore.iova+8U))!=0)return error;
	if((error=adreno_write64(exec,AD_CP_RPTR_BV,cfg->memstore.iova+12U))!=0)return error;
	W(AD_RBBM_INT_CLEAR,UINT32_MAX);
	W(AD_RBBM_INT_MASK,AD_IRQ_FENCE|AD_IRQ_HANG|AD_IRQ_ERROR);
	W(AD_CP_SQE_CNTL,1U);
	#undef W
	if((error=adreno_a830_pwrup(exec))!=0)return error;
	if((error=publish(exec,init,ARRAY_SIZE(init)))|| (error=ring_idle(exec)))return error;
	if(cfg->zap){
		if((error=cfg->ops->zap(cfg->context,true))!=0)return error;
		exec->zap_on=true;
		if((error=publish(exec,secure,ARRAY_SIZE(secure)))!=0)return error;
		if((error=ring_idle(exec)))return error;
	}else if((error=adreno_write(exec,AD_RBBM_SECVID_TRUST_CNTL,0U))!=0)return error;
	return adreno_a830_nonsecure(exec);
}
static int shutdown(adreno_exec*exec,bool force);
static int start(adreno_exec*exec){
	const adreno_exec_config*cfg;
	const char*stage="power";
	int error;
	if(!exec||!(cfg=exec->config))return EINVAL;
	if(exec->state!=ADRENO_EXEC_OFF&&exec->state!=ADRENO_EXEC_STOPPED)return EBUSY;
	if((error=cfg->ops->power(cfg->context,true))!=0){
		exec->state=ADRENO_EXEC_STOPPED;
		return error;
	}
	exec->power_on=true;
	if((error=cfg->ops->secure_init(cfg->context))!=0){stage="secure init";goto fail;}
	if((error=adreno_gmu_start(exec))!=0){stage="gmu start";goto fail;}
	exec->state=ADRENO_EXEC_GMU;
	if((error=adreno_oob(exec,true))!=0){stage="oob";goto fail;}
	exec->wptr=0;
	memzero(cfg->memstore.cpu,cfg->memstore.size);
	if((error=cp_start(exec))!=0){stage="cp start";goto fail;}
	if((error=adreno_a830_hwcg(exec))!=0){stage="hwcg";goto fail;}
	if((error=adreno_oob(exec,false))!=0){stage="oob off";goto fail;}
	__atomic_store_n(&exec->irq_error,0U,__ATOMIC_RELEASE);
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	exec->state=ADRENO_EXEC_RUNNING;
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	return 0;
fail:
	log_err("adreno: start failed in %s: %s",stage,strerror(error));
	if(cfg->ops->report_faults)cfg->ops->report_faults(cfg->context);
	exec->state=ADRENO_EXEC_FAULT;
	(void)shutdown(exec,true);
	return error;
}
static int submit(adreno_exec*exec,const uint32_t*words,unsigned count,uint32_t*fence){
	uint32_t buffer[256],next;
	uintn_t flags;
	int error;
	if(!exec||!words||!count||count>248U||!fence)return EINVAL;
	flags=spinlock_lock_irqsave(&exec->ring_lock);
	if(exec->state!=ADRENO_EXEC_RUNNING||__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){error=EIO;goto out;}
	if(exec->submitted==UINT32_MAX){error=EOVERFLOW;goto out;}
	next=exec->submitted+1U;
	memcpy(buffer,words,count*4U);
	buffer[count++]=adreno_pkt7(AD_CP_EVENT,4U);
	buffer[count++]=AD_EVENT_CACHE_CLEAN|BIT(27)|BIT(31);
	buffer[count++]=(uint32_t)exec->config->memstore.iova;
	buffer[count++]=(uint32_t)(exec->config->memstore.iova>>32);
	buffer[count++]=next;
	{
		uint32_t old_wptr=exec->wptr;
		exec->submitted=next;
		error=publish(exec,buffer,count);
		if(error)exec->submitted--,exec->wptr=old_wptr;
		else *fence=next;
	}
out:
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	return error;
}
int adreno_exec_nop(adreno_exec*exec,uint32_t*fence){
	uint32_t words[]={adreno_pkt7(AD_CP_NOP,1U),0U};
	return adreno_exec_submit(exec,words,ARRAY_SIZE(words),fence);
}
bool adreno_exec_irq(adreno_exec*exec){
	uint32_t status,done;
	bool handled=false;
	uintn_t flags;
	if(!exec||!exec->config)return false;
	flags=spinlock_lock_irqsave(&exec->ring_lock);
	if(exec->state!=ADRENO_EXEC_RUNNING||!exec->power_on||
		adreno_read(exec,AD_RBBM_INT_STATUS,&status)||!status)goto out;
	(void)adreno_write(exec,AD_RBBM_INT_CLEAR,status);
	if(status&(AD_IRQ_HANG|AD_IRQ_ERROR))__atomic_store_n(&exec->irq_error,status,__ATOMIC_RELEASE);
	if(status&AD_IRQ_FENCE){
		adreno_barrier();
		done=*(volatile uint32_t*)exec->config->memstore.cpu;
		if(done>exec->submitted)__atomic_store_n(&exec->irq_error,EPROTO,__ATOMIC_RELEASE);
		else __atomic_store_n(&exec->completed,done,__ATOMIC_RELEASE);
	}
	handled=true;
out:
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	return handled;
}
static int wait(adreno_exec*exec,uint32_t fence,unsigned timeout){
	uint64_t start;
	if(!exec||!fence||fence>exec->submitted)return EINVAL;
	start=adreno_now(exec);
	do{
		(void)adreno_exec_irq(exec);
		if(fence<=exec->failed_through||__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return EIO;
		if(__atomic_load_n(&exec->completed,__ATOMIC_ACQUIRE)>=fence)return 0;
		adreno_progress(exec);
	}while(adreno_now(exec)-start<timeout);
	__atomic_store_n(&exec->irq_error,ETIMEDOUT,__ATOMIC_RELEASE);
	return ETIMEDOUT;
}
static int shutdown(adreno_exec*exec,bool force){
	int error;
	if(!exec||!exec->config)return EINVAL;
	if(!exec->power_on){exec->state=ADRENO_EXEC_STOPPED;return 0;}
	if(!force&&(error=ring_idle(exec))!=0)return error;
	if(force)exec->failed_through=exec->submitted;
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	exec->state=ADRENO_EXEC_FAULT;
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	int gmu_error=adreno_gmu_stop(exec,force);
	if(gmu_error&&!force)return gmu_error;
	if(exec->zap_on){
		if((error=exec->config->ops->zap(exec->config->context,false))!=0)return gmu_error?:error;
		exec->zap_on=false;
	}
	if((error=exec->config->ops->power(exec->config->context,false))!=0)return gmu_error?:error;
	exec->power_on=false,exec->state=ADRENO_EXEC_STOPPED;
	return gmu_error;
}
static int recover(adreno_exec*exec){
	int error;
	if(!exec||!exec->power_on)return EINVAL;
	if((error=shutdown(exec,true))!=0)return error;
	exec->recoveries++;
	return start(exec);
}
int adreno_exec_handoff(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	mutex_lock_uninterruptible(&exec->lock);
	error=shutdown(exec,false);
	if(!error)error=exec->config->ops->release(exec->config->context);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_start(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	mutex_lock_uninterruptible(&exec->lock);
	error=start(exec);
	mutex_unlock(&exec->lock);
	return error;
}
static int stop(adreno_exec*exec,bool force){
	int error;
	if(!exec||!exec->config)return EINVAL;
	mutex_lock_uninterruptible(&exec->lock);
	error=shutdown(exec,force);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_stop(adreno_exec*exec){return stop(exec,false);}
int adreno_exec_abort(adreno_exec*exec){return stop(exec,true);}
int adreno_exec_recover(adreno_exec*exec){
	int error;
	if(!exec||!exec->config)return EINVAL;
	mutex_lock_uninterruptible(&exec->lock);
	error=recover(exec);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_submit(adreno_exec*exec,const uint32_t*words,unsigned count,uint32_t*fence){
	int error;
	if(!exec||!exec->config)return EINVAL;
	mutex_lock_uninterruptible(&exec->lock);
	error=submit(exec,words,count,fence);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_wait(adreno_exec*exec,uint32_t fence,unsigned timeout){
	int error;
	if(!exec||!exec->config)return EINVAL;
	mutex_lock_uninterruptible(&exec->lock);
	error=wait(exec,fence,timeout);
	mutex_unlock(&exec->lock);
	return error;
}
int adreno_exec_blit_wait(adreno_exec*exec,const adreno_2d_op*op,unsigned timeout){
	uint32_t words[128],fence;
	unsigned count;
	int error;
	if(!exec||!exec->config)return EINVAL;
	if((error=adreno_2d_emit(op,words,ARRAY_SIZE(words),&count)))return error;
	mutex_lock_uninterruptible(&exec->lock);
	error=submit(exec,words,count,&fence);
	if(!error)error=wait(exec,fence,timeout);
	if(error&&__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))(void)shutdown(exec,true);
	mutex_unlock(&exec->lock);
	return error;
}

int adreno_exec_indirect_wait(adreno_exec*exec,const adreno_mem*commands,unsigned count,unsigned timeout){
	return adreno_exec_indirects_wait(exec,commands,&count,1,timeout);
}

int adreno_exec_indirects_wait(adreno_exec*exec,const adreno_mem*commands,
	const unsigned*ends,unsigned buffers,unsigned timeout){
	uint32_t fence,words[64];
	unsigned start=0;
	int error;
	if(!exec||!exec->config||!commands||!ends||!buffers||buffers>ARRAY_SIZE(words)/4U||
		!memory_valid(commands,(size_t)ends[buffers-1]*4U,4U,false))return EINVAL;
	for(unsigned i=0;i<buffers;i++){
		if(ends[i]<=start||ends[i]-start>0xfffffU)return EINVAL;
		uint64_t address=commands->iova+(uint64_t)start*4U;
		words[i*4]=adreno_pkt7(0x3fU,3U),words[i*4+1]=address;
		words[i*4+2]=address>>32,words[i*4+3]=ends[i]-start;
		start=ends[i];
	}
	adreno_barrier();
	mutex_lock_uninterruptible(&exec->lock);
	error=adreno_gmu_active(exec,true);
	if(!error)error=submit(exec,words,buffers*4U,&fence);
	if(!error)error=wait(exec,fence,timeout);
	if(exec->state==ADRENO_EXEC_RUNNING&&!__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){
		int idle=adreno_gmu_active(exec,false);
		if(!error)error=idle;
	}
	if(error&&__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)){
		if(exec->power_on&&exec->config->ops->report_faults)exec->config->ops->report_faults(exec->config->context);
		(void)shutdown(exec,true);
	}
	mutex_unlock(&exec->lock);
	return error;
}
