/* SPDX-License-Identifier: GPL-2.0-only */
#include"a6xx.h"

static int validate(const adreno_exec_config*cfg){
	const adreno_info*info=cfg->info;
	if(!info->block||!info->init||!info->init_count||!info->protect||
		info->protect_count!=info->protect_slots||info->protect_slots!=48U||
		cfg->gx_count<2U||cfg->gx_count>16U||cfg->cx_count<2U||cfg->cx_count>4U||
		!cfg->bw_table||cfg->bw_words!=160U||(cfg->gbif_count&&!cfg->gbif))return EINVAL;
	if(!adreno_memory_valid(&cfg->sqe,4U,4096U,false)||
		!adreno_memory_valid(&cfg->pwrup,8192U,4096U,false))return ERANGE;
	return adreno_block_memory_valid(cfg);
}
static int idle(adreno_exec*exec){
	int error=adreno_poll(exec,AD_CP_RPTR,UINT32_MAX,exec->wptr,100U);
	if(!error)error=adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U);
	return error?:adreno_poll(exec,A6_RBBM_STATUS,UINT32_MAX&~BIT(0),0U,100U);
}
static int pwrup(adreno_exec*exec){
	const uint32_t regs[]={0xe09U,0xe0aU,0xe07U,0xe08U,0xe0bU,0xe0cU,
		0xe0dU,0xe0eU,0xe17U,0xe01U,0x8e08U,0x8e28U,0x8e50U,0xe3aU,0xe19U,0xb602U};
	uint32_t*list=exec->config->pwrup.cpu;
	int error;
	memzero(list,exec->config->pwrup.size);
	/* Three lock words followed by packed IFPC/preemption/dynamic lengths. */
	list[3]=ARRAY_SIZE(regs)<<8;
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++){
		list[4U+i*2U]=regs[i];
		if((error=adreno_read(exec,regs[i],&list[5U+i*2U])))return error;
	}
	adreno_barrier();
	return 0;
}
static int cp_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	const adreno_info*info=cfg->info;
	uint32_t init[]={adreno_pkt7(AD_CP_THREAD,1U),BIT(27),adreno_pkt7(AD_CP_ME_INIT,7U),
		BIT(0)|BIT(1)|BIT(3)|BIT(6)|BIT(8),3U,0x20000000U,2U,
		(uint32_t)cfg->pwrup.iova,(uint32_t)(cfg->pwrup.iova>>32),BIT(31)};
	uint32_t secure[]={adreno_pkt7(AD_CP_SECURE_MODE,1U),0U};
	int error;
	#define W(r,v) do{if((error=adreno_write(exec,r,v)))return error;}while(0)
	if((error=adreno_poll(exec,A6_GMU_POWER,BIT(6),0U,10U)))return error;
	W(0xa00U,0U);W(AD_GBIF_HALT,0U);
	for(unsigned i=0;i<info->init_count;i++)W(info->init[i].reg,info->init[i].value);
	if((error=adreno_write64(exec,0xf800U,0U)))return error;
	W(0xf802U,0U);
	if((error=adreno_write64(exec,0xe09U,UINT64_C(0x1fffffffff000)))||
		(error=adreno_write64(exec,0xe07U,UINT64_C(0x1fffffffff000)))||
		(error=adreno_write64(exec,0xe0bU,info->gmem_base))||
		(error=adreno_write64(exec,0xe0dU,info->gmem_base+info->gmem-1U)))return error;
	for(unsigned pipe=1U;pipe<=2U;pipe++){
		W(0xa00U,pipe<<12);W(0x8602U,(info->highest_bank_bit-13U)<<5);
	}
	W(0xa00U,0U);
	for(unsigned i=0;i<info->protect_count;i++)if(info->protect[i])W(0x850U+i,info->protect[i]);
	if((error=adreno_write64(exec,0x830U,cfg->sqe.iova))||
		(error=adreno_write64(exec,AD_CP_RB_BASE,cfg->ring.iova))||
		(error=adreno_write64(exec,AD_CP_RPTR_ADDR,cfg->memstore.iova+8U))||
		(error=adreno_write64(exec,0xa98U,cfg->memstore.iova+12U)))return error;
	W(AD_CP_RB_CNTL,12U|(2U<<8));
	W(0x37U,UINT32_MAX);W(A6_RBBM_INT_MASK,AD_IRQ_FENCE|AD_IRQ_HANG|AD_IRQ_ERROR);
	W(A6_CP_SQE_CNTL,1U);
	#undef W
	if((error=pwrup(exec))||
		(error=adreno_ring_publish(exec,init,ARRAY_SIZE(init)))||
		(error=adreno_ring_idle(exec)))return error;
	if(!cfg->zap)return adreno_write(exec,AD_RBBM_SECVID_TRUST_CNTL,0U);
	if((error=cfg->ops->zap(cfg->context,true)))return error;
	exec->zap_on=true;
	if((error=adreno_ring_publish(exec,secure,ARRAY_SIZE(secure))))return error;
	return adreno_ring_idle(exec);
}
static unsigned fence(adreno_exec*exec,uint32_t*words,uint32_t sequence){
	words[0]=adreno_pkt7(AD_CP_EVENT,4U);
	words[1]=AD_EVENT_CACHE_CLEAN|BIT(27)|BIT(31);
	words[2]=(uint32_t)exec->config->memstore.iova;
	words[3]=(uint32_t)(exec->config->memstore.iova>>32),words[4]=sequence;
	return 5U;
}
static int hwcg(adreno_exec*exec){
	int error=adreno_write(exec,AD_GMU_CGC_MODE,exec->config->info->gmu_cgc);
	if(!error)error=adreno_write(exec,AD_GMU_CGC_DELAY,0x10111U);
	if(!error)error=adreno_write(exec,AD_GMU_CGC_HYST,0x5555U);
	return error?:adreno_write(exec,0xaeU,0U);
}
static const uint32_t required[]={A6_CP_SQE_CNTL,A6_GMU_POWER,0x27839U,0xa98U};
const adreno_backend adreno_gen7_backend={
	.platform=&adreno_gen6_platform_ops,.gfx2d=&adreno_shared_gfx2d_ops,
	.secure_after_oob=true,.paint=true,.paint_isa=7U,
	.required=required,.required_count=ARRAY_SIZE(required),
	.rptr=AD_CP_RPTR,.wptr=AD_CP_WPTR,.int_status=0x201U,.int_clear=0x37U,.int_mask=A6_RBBM_INT_MASK,
	.irq_fence=AD_IRQ_FENCE,.irq_fault=AD_IRQ_HANG|AD_IRQ_ERROR,
	.packet=adreno_pkt7,.validate=validate,.cp_start=cp_start,.idle=idle,.hwcg=hwcg,.fence=fence,
	.gmu_start=adreno_block_gmu_start,.gmu_stop=adreno_block_gmu_stop,
	.oob=adreno_block_oob,.active=adreno_block_active,.gmu_irq=adreno_gen6_gmu_irq,
	.fault_state=adreno_gen6_fault_state,.emit_2d=adreno_gen6_2d_emit,
};
