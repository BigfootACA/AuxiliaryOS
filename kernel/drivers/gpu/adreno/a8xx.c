/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"

extern int adreno_gen8_init(adreno_exec*exec);
extern int adreno_gen8_pwrup(adreno_exec*exec);
extern int adreno_gen8_hwcg(adreno_exec*exec);
extern int adreno_gen8_nonsecure(adreno_exec*exec);
extern void adreno_gen6_fault_state(adreno_exec*exec);

static int validate(const adreno_exec_config*cfg){
	int error;
	if((error=adreno_gen8_config_valid(cfg->info)))return error;
	if(cfg->gx_count<2U||cfg->gx_count>18U||cfg->cx_count<2U||cfg->cx_count>4U||
		!cfg->bw_table||!cfg->bw_words||cfg->bw_words>255U||
		(cfg->gbif_count&&!cfg->gbif))return EINVAL;
	if(!adreno_memory_valid(&cfg->hfi,ADRENO_HFI_BUFFER_BYTES,4096U,true)||
		cfg->hfi.iova<0x60004000U||cfg->hfi.iova+cfg->hfi.size>0x80000000U||
		!adreno_memory_valid(&cfg->pwrup,8192U,4096U,false)||
		!adreno_memory_valid(&cfg->sqe,4U,4096U,false)||!adreno_memory_valid(&cfg->aqe,4U,4096U,false)||
		!adreno_memory_valid(&cfg->log,4096U,4096U,true)||cfg->log.size>256U*4096U||
		cfg->log.iova<0x60004000U||cfg->log.iova+cfg->log.size>0x80000000U||
		!adreno_memory_valid(&cfg->icache,0xffc000U,4096U,true)||cfg->icache.iova!=0x4000U||
		!adreno_memory_valid(&cfg->dummy,16384U,4096U,true)||cfg->dummy.iova!=0x60000000U||
		!adreno_memory_valid(&cfg->debug,7U*4096U,4096U,true)||cfg->debug.iova!=0x60400000U)return ERANGE;
	return 0;
}

static int idle(adreno_exec*exec){
	int error=adreno_poll(exec,AD_CP_RPTR,UINT32_MAX,exec->wptr,100U);
	if(!error)error=adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U);
	return error?:adreno_poll(exec,AD_RBBM_STATUS,~1U,0U,100U);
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
	if((error=adreno_gen8_init(exec)))return error;
	if((error=adreno_write64(exec,AD_CP_SQE_BASE,cfg->sqe.iova))!=0)return error;
	if((error=adreno_write64(exec,AD_CP_AQE_BASE,cfg->aqe.iova))!=0)return error;
	if((error=adreno_write64(exec,AD_CP_RB_BASE,cfg->ring.iova))!=0)return error;
	W(AD_CP_RB_CNTL,12U|(2U<<8));
	if((error=adreno_write64(exec,AD_CP_RPTR_ADDR,cfg->memstore.iova+8U))!=0)return error;
	if((error=adreno_write64(exec,AD_CP_RPTR_BV,cfg->memstore.iova+12U))!=0)return error;
	W(AD_RBBM_INT_CLEAR,UINT32_MAX);
	/* before a line can rise for this start: what the system before, or a fault that was recovered from, left */
	if((error=adreno_read(exec,AD_CP_FAULT_RECORD,&exec->fault_seen))!=0)return error;
	if(exec->fault_seen)log_info("CP fault record %#x is from before this start",exec->fault_seen);
	W(AD_RBBM_INT_MASK,AD_IRQ_FENCE|AD_IRQ_HANG|AD_IRQ_ERROR);
	W(AD_CP_SQE_CNTL,1U);
	#undef W
	if((error=adreno_gen8_pwrup(exec))!=0)return error;
	if((error=adreno_ring_publish(exec,init,ARRAY_SIZE(init)))|| (error=adreno_ring_idle(exec)))return error;
	if(cfg->zap){
		if((error=cfg->ops->zap(cfg->context,true))!=0)return error;
		exec->zap_on=true;
		if((error=adreno_ring_publish(exec,secure,ARRAY_SIZE(secure)))!=0)return error;
		if((error=adreno_ring_idle(exec)))return error;
	}else if((error=adreno_write(exec,AD_RBBM_SECVID_TRUST_CNTL,0U))!=0)return error;
	return adreno_gen8_nonsecure(exec);
}

static unsigned begin(adreno_exec*exec,uint32_t*words){
	(void)exec;
	words[0]=adreno_pkt7(AD_CP_THREAD,1U),words[1]=BIT(27)|1U;
	words[2]=adreno_pkt7(AD_CP_EVENT,1U),words[3]=0x33U;
	return 4U;
}
static unsigned fence(adreno_exec*exec,uint32_t*words,uint32_t sequence){
	unsigned used=0;
	words[used++]=adreno_pkt7(AD_CP_THREAD,1U),words[used++]=BIT(27)|1U;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=0x21U;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=0x20U;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=AD_EVENT_CACHE_CLEAN;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=0x19U;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=0x18U;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=0x33U;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=1U;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=0x35U;
	words[used++]=adreno_pkt7(AD_CP_EVENT,1U),words[used++]=1U;
	words[used++]=adreno_pkt7(AD_CP_WAIT_IDLE,0U);
	/* A register read stops CP prefetch from crossing the submit boundary. */
	uint64_t scratch=exec->config->memstore.iova+24U;
	words[used++]=adreno_pkt7(0x3eU,3U);
	words[used++]=0x8e9U|(2U<<18)|BIT(30);
	words[used++]=scratch,words[used++]=scratch>>32;
	words[used++]=adreno_pkt7(AD_CP_EVENT,4U);
	words[used++]=AD_EVENT_CACHE_CLEAN|BIT(27)|BIT(31);
	words[used++]=exec->config->memstore.iova;
	words[used++]=exec->config->memstore.iova>>32;
	words[used++]=sequence;
	return used;
}

static bool gmu_irq(adreno_exec*exec,bool hfi){
	return adreno_exec_gmu_irq(exec,hfi);
}

static const uint32_t required[]={AD_CP_SQE_CNTL,AD_GMU_AO_STATUS,AD_RSCC_BUSY};
static int emit_2d(adreno_exec*exec,const adreno_2d_op*op,uint32_t*words,unsigned capacity,unsigned*count){
	(void)exec;
	return adreno_2d_emit(op,words,capacity,count);
}
const adreno_backend adreno_gen8_backend={
	.platform=&adreno_gen8_platform_ops,
	.gfx2d=&adreno_shared_gfx2d_ops,.emit_2d=emit_2d,.paint=true,.profile=true,
	.required=required,.required_count=ARRAY_SIZE(required),
	.rptr=AD_CP_RPTR,.wptr=AD_CP_WPTR,
	.int_status=AD_RBBM_INT_STATUS,.int_clear=AD_RBBM_INT_CLEAR,.int_mask=AD_RBBM_INT_MASK,
	.irq_fence=AD_IRQ_FENCE,.irq_fault=AD_IRQ_HANG|AD_IRQ_ERROR,.irq_pulse=true,.fault_record=AD_CP_FAULT_RECORD,
	.packet=adreno_pkt7,.validate=validate,.cp_start=cp_start,.idle=idle,
	.hwcg=adreno_gen8_hwcg,.begin=begin,.fence=fence,.gmu_start=adreno_gen8_gmu_start,
	.gmu_stop=adreno_gen8_gmu_stop,.oob=adreno_gen8_oob,.active=adreno_gen8_active,
	.gmu_irq=gmu_irq,.fault_state=adreno_gen6_fault_state,
};
