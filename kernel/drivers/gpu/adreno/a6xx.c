/* SPDX-License-Identifier: GPL-2.0-only */
#include"a6xx.h"
#include<kernel/core/kernel.h>

static int validate(const adreno_exec_config*cfg){
	bool legacy=cfg->info->gmu==ADRENO_GMU_LEGACY;
	if(cfg->info->highest_bank_bit<13U||cfg->info->highest_bank_bit>16U||
		!cfg->info->gmem||!cfg->info->init||!cfg->info->init_count||
		!cfg->info->protect||!cfg->info->protect_count||
		cfg->info->protect_count>cfg->info->protect_slots||
		(legacy&&(!cfg->firmware_size||cfg->firmware_size>32768U||(cfg->firmware_size&3U)))||
		(cfg->gbif_count&&!cfg->gbif)||
		cfg->gx_count<2U||cfg->gx_count>16U||cfg->cx_count<2U||cfg->cx_count>4U||
		!cfg->bw_table||cfg->bw_words!=160U)return EINVAL;
	if(legacy&&(!adreno_memory_valid(&cfg->hfi,16384U,4096U,true)||
		!adreno_memory_valid(&cfg->debug,16384U,4096U,true)||
		!adreno_memory_valid(&cfg->log,16384U,4096U,true)))return ERANGE;
	if(!adreno_memory_valid(&cfg->sqe,4U,4096U,legacy)||
		!adreno_memory_valid(&cfg->ring,32768U,4096U,legacy)||
		!adreno_memory_valid(&cfg->memstore,4096U,4096U,legacy))return ERANGE;
	if(cfg->hwcg)return legacy?adreno_gen6_hwcg_validate(cfg->info->hwcg_data):ENOTSUP;
	return legacy?0:adreno_block_memory_valid(cfg);
}
bool adreno_gen6_sqe_has_whereami(const void*data,size_t size){
	uint32_t version,patch;
	if(!data||size<sizeof(version))return false;
	memcpy(&version,data,sizeof(version));
	if((version&0xfffU)>=0x190U)return true;
	if((version&15U)!=10U||size<3U*sizeof(uint32_t))return false;
	memcpy(&patch,(const uint8_t*)data+2U*sizeof(uint32_t),sizeof(patch));
	return (patch&15U)>=1U;
}
static int get_rptr(adreno_exec*exec,uint32_t*rptr){
	if(!exec->has_whereami)return adreno_read(exec,AD_CP_RPTR,rptr);
	*rptr=*(volatile uint32_t*)((uint8_t*)exec->config->memstore.cpu+8U);
	adreno_barrier();
	return 0;
}
static unsigned flush(adreno_exec*exec,uint32_t*words){
	if(!exec->has_whereami)return 0;
	uint64_t shadow=exec->config->memstore.iova+8U;
	words[0]=adreno_pkt7(AD_CP_WHERE_AM_I,2U),words[1]=shadow,words[2]=shadow>>32;
	return 3U;
}
static int write_wptr(adreno_exec*exec,uint32_t wptr){
	uint64_t start=adreno_now(exec);
	uint32_t status;
	int error;
	do{
		if((error=adreno_write(exec,AD_CP_WPTR,wptr)))return error;
		adreno_barrier();
		if((error=adreno_read(exec,AD_GMU_FENCE_STATUS,&status)))return error;
		if(!(status&BIT(0)))return 0;
		exec->wptr_retries++;
		usleep(10U);
		adreno_progress(exec);
	}while(adreno_now(exec)-start<2U);
	exec->wptr_timeouts++;
	return ETIMEDOUT;
}
static int idle(adreno_exec*exec){
	int error;
	if(exec->has_whereami){
		uint64_t start=adreno_now(exec);
		uint32_t rptr;
		do{
			if((error=get_rptr(exec,&rptr)))return error;
			if(rptr==exec->wptr)break;
			if(adreno_now(exec)-start>=100U)return ETIMEDOUT;
			adreno_progress(exec);
		}while(true);
		error=0;
	}else error=adreno_poll(exec,AD_CP_RPTR,UINT32_MAX,exec->wptr,100U);
	if(!error)error=adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U);
	return error?:adreno_poll(exec,A6_RBBM_STATUS,UINT32_MAX&~BIT(0),0U,100U);
}

static int cp_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	uint32_t boot[]={adreno_pkt7(AD_CP_ME_INIT,8U),0x2fU,3U,0x20000000U,0U,0U,0U,0U,0U};
	uint32_t secure[]={adreno_pkt7(AD_CP_SECURE_MODE,1U),0U};
	int error;
	exec->has_whereami=cfg->info->family==ADRENO_6XX_GEN1&&
		adreno_gen6_sqe_has_whereami(cfg->sqe.cpu,cfg->sqe.size);
	if(cfg->info->family==ADRENO_6XX_GEN1){
		uint32_t version;
		memcpy(&version,cfg->sqe.cpu,sizeof(version));
		log_debug("Adreno SQE version %#x RPTR %s",version&0xfffU,exec->has_whereami?"shadow":"register");
	}
	if((error=adreno_poll(exec,A6_GMU_POWER,BIT(6),0U,10U)))return error;
	for(unsigned i=0;i<cfg->info->init_count;i++){
		if(cfg->hwcg&&cfg->info->init[i].reg==0xaeU){
			if((error=adreno_gen6_hwcg(exec,true)))return error;
			log_debug("Adreno HWCG enabled before CP startup");
		}else if((error=adreno_write(exec,cfg->info->init[i].reg,cfg->info->init[i].value)))return error;
	}
	if((error=adreno_write64(exec,0xf800U,0U))||
		(error=adreno_write(exec,0xf802U,0U))||
		(error=adreno_write64(exec,0xe05U,UINT64_C(0x1fffffffff000)+0xfc0U))||
		(error=adreno_write64(exec,0xe07U,UINT64_C(0x1fffffffff000)))||
		(error=adreno_write64(exec,0xe09U,UINT64_C(0x1fffffffff000))))return error;
	if(cfg->info->gmem_base&&
		((error=adreno_write64(exec,0xe0bU,cfg->info->gmem_base))||
		(error=adreno_write64(exec,0xe0dU,cfg->info->gmem_base+cfg->info->gmem-1U))))return error;
	uint32_t hbb=cfg->info->highest_bank_bit-13U,ubwc=(hbb&3U)<<1;
	bool ubwc4=cfg->info->ubwc_version>=4U;
	if((error=adreno_write(exec,0x8e08U,ubwc|(ubwc4?BIT(11)|BIT(4):0U)))||
		(error=adreno_write(exec,0xb604U,ubwc))||
		(error=adreno_write(exec,0xae02U,ubwc|(ubwc4?2U<<4:0U)))||
		(error=adreno_write(exec,0xe01U,(hbb&3U)<<21))||
		(error=adreno_write(exec,0x534U,ubwc4?1U:0U)))return error;
	for(unsigned i=0;i<cfg->info->protect_count;i++){
		unsigned slot=i+1U==cfg->info->protect_count?cfg->info->protect_slots-1U:i;
		if((error=adreno_write(exec,0x850U+slot,cfg->info->protect[i])))return error;
	}
	if((cfg->info->apriv||exec->has_whereami)&&
		(error=adreno_write64(exec,0x804U,cfg->memstore.iova+8U)))return error;
	if((error=adreno_write64(exec,0x830U,cfg->sqe.iova))||
		(error=adreno_write64(exec,AD_CP_RB_BASE,cfg->ring.iova))||
		(error=adreno_write(exec,AD_CP_RB_CNTL,12U|(2U<<8)|(cfg->info->apriv?0U:BIT(27))))||
		(error=adreno_write(exec,0x37U,UINT32_MAX))||
		(error=adreno_write(exec,A6_RBBM_INT_MASK,AD_IRQ_FENCE|BIT(23)|BIT(1)|BIT(9)|BIT(24)|BIT(25)))||
		(error=adreno_write(exec,A6_CP_SQE_CNTL,1U)))return error;
	if((error=adreno_ring_publish(exec,boot,ARRAY_SIZE(boot)))||
		(error=adreno_ring_idle(exec)))return error;
	if(!cfg->zap)return adreno_write(exec,AD_RBBM_SECVID_TRUST_CNTL,0U);
	if((error=cfg->ops->zap(cfg->context,true)))return error;
	exec->zap_on=true;
	if((error=adreno_ring_publish(exec,secure,ARRAY_SIZE(secure))))return error;
	return adreno_ring_idle(exec);
}
static unsigned timestamp(uint32_t*words,unsigned event,uint64_t address,uint32_t value){
	words[0]=adreno_pkt7(AD_CP_EVENT,4U),words[1]=event;
	words[2]=address,words[3]=address>>32,words[4]=value;
	return 5U;
}
static unsigned event(uint32_t*words,unsigned value){
	words[0]=adreno_pkt7(AD_CP_EVENT,1U),words[1]=value;
	return 2U;
}
static unsigned begin(adreno_exec*exec,uint32_t*words){
	(void)exec;
	return event(words,0x31U);
}
static unsigned fence(adreno_exec*exec,uint32_t*words,uint32_t sequence){
	uint64_t scratch=exec->config->memstore.iova+16U;
	unsigned used=timestamp(words,0x1dU,scratch,0U);
	used+=timestamp(words+used,0x1cU,scratch,0U);
	used+=timestamp(words+used,4U,scratch,0U);
	used+=event(words+used,0x19U);
	used+=event(words+used,0x18U);
	used+=event(words+used,0x31U);
	words[used++]=adreno_pkt7(AD_CP_WAIT_IDLE,0U);
	/* A register read stops CP prefetch from crossing the submit boundary. */
	words[used++]=adreno_pkt7(0x3eU,3U);
	words[used++]=0x982U|(2U<<18)|BIT(30);
	words[used++]=scratch+8U,words[used++]=(scratch+8U)>>32;
	return used+timestamp(words+used,4U|BIT(31),exec->config->memstore.iova,sequence);
}
static void capture_fault(adreno_exec*exec,uint32_t status){
	const uint32_t regs[]={0x823U,0x824U,0x821U,AD_CP_RPTR,
		0x928U,0x929U,0x92aU,0x92bU,0x92cU,0x92dU};
	if(!(status&BIT(9)))return;
	exec->fault_regs[0]=(adreno_reg){.reg=0x201U,.value=status};
	exec->fault_count=1U;
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++){
		uint32_t value;
		if(adreno_read(exec,regs[i],&value))break;
		exec->fault_regs[exec->fault_count++]=(adreno_reg){.reg=regs[i],.value=value};
	}
	if(exec->fault_count>1U&&(exec->fault_regs[1].value&BIT(0))){
		uint32_t value;
		if(!adreno_write(exec,0x908U,1U)&&!adreno_read(exec,0x909U,&value))
			exec->fault_regs[exec->fault_count++]=(adreno_reg){.reg=0x909U,.value=value};
	}
}
static const uint32_t required[]={A6_CP_SQE_CNTL,A6_GMU_POWER,AD_GMU_AO_STATUS,AD_GMU_FENCE_STATUS};
static int hwcg(adreno_exec*exec){
	const adreno_info*info=exec->config->info;
	uint32_t value;
	int error;
	if((error=adreno_write(exec,0x23b09U,info->gmu_cgc))||
		(error=adreno_write(exec,0x23b0aU,0x10111U))||
		(error=adreno_write(exec,0x23b0bU,0x5555U))||
		(error=adreno_read(exec,0x1a880U,&value))||
		(error=adreno_write(exec,0x1a880U,value&~1U)))return error;
	for(unsigned i=0;i<info->hwcg_count;i++)
		if((error=adreno_write(exec,info->hwcg[i].reg,info->hwcg[i].value)))return error;
	return adreno_write(exec,0x1a880U,value|1U);
}
const adreno_backend adreno_gen6_block_backend={
	.platform=&adreno_gen6_platform_ops,.gfx2d=&adreno_shared_gfx2d_ops,
	.secure_after_oob=true,.paint=true,.paint_isa=6U,
	.required=required,.required_count=ARRAY_SIZE(required),
	.rptr=AD_CP_RPTR,.wptr=AD_CP_WPTR,.int_status=0x201U,.int_clear=0x37U,.int_mask=A6_RBBM_INT_MASK,
	.irq_fence=AD_IRQ_FENCE,.irq_fault=BIT(23)|BIT(1)|BIT(9)|BIT(24)|BIT(25),
	.capture_fault=capture_fault,
	.packet=adreno_pkt7,.validate=validate,.cp_start=cp_start,.idle=idle,.begin=begin,.fence=fence,.hwcg=hwcg,
	.write_wptr=write_wptr,
	.gmu_start=adreno_gen6_block_gmu_start,.gmu_stop=adreno_gen6_block_gmu_stop,
	.oob=adreno_block_oob,.active=adreno_block_active,.gmu_irq=adreno_gen6_gmu_irq,
	.fault_state=adreno_gen6_fault_state,.emit_2d=adreno_gen6_2d_emit,
};
const adreno_backend adreno_gen6_backend={
	.platform=&adreno_gen6_platform_ops,
	.gfx2d=&adreno_shared_gfx2d_ops,
	.secure_after_oob=true,.paint=true,.paint_isa=6U,.profile=true,
	.required=required,.required_count=ARRAY_SIZE(required),
	.rptr=AD_CP_RPTR,.wptr=AD_CP_WPTR,.int_status=0x201U,.int_clear=0x37U,.int_mask=A6_RBBM_INT_MASK,
	.irq_fence=AD_IRQ_FENCE,.irq_fault=BIT(23)|BIT(1)|BIT(9)|BIT(24)|BIT(25),
	.capture_fault=capture_fault,
	.packet=adreno_pkt7,.validate=validate,.cp_start=cp_start,.idle=idle,.begin=begin,.fence=fence,
	.get_rptr=get_rptr,.write_wptr=write_wptr,.flush=flush,
	.gmu_start=adreno_gen6_gmu_start,.gmu_stop=adreno_gen6_gmu_stop,
	.oob=adreno_gen6_oob,.active=adreno_gen6_active,.gmu_irq=adreno_gen6_gmu_irq,
	.fault_state=adreno_gen6_fault_state,.emit_2d=adreno_gen6_2d_emit,
};
