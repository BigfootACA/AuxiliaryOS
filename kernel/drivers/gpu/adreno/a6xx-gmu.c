/* SPDX-License-Identifier: GPL-2.0-only */
#include"a6xx.h"

static int oob(adreno_exec*exec,unsigned request,unsigned ack,unsigned clear,bool on){
	int error=adreno_write(exec,AD_GMU_INTR_SET,BIT(on?request:clear));
	if(error||!on)return error;
	if((error=adreno_poll(exec,AD_GMU_INTR_INFO,BIT(ack),BIT(ack),10U)))return error;
	return adreno_write(exec,AD_GMU_INTR_CLR,BIT(ack));
}
int adreno_gen6_oob(adreno_exec*exec,bool on){
	int error=oob(exec,16U,24U,24U,on);
	if(!error&&on)error=adreno_poll(exec,A6_GMU_POWER,BIT(6),0U,10U);
	if(!error&&!on)error=oob(exec,22U,30U,30U,false);
	if(!error)exec->oob=on;
	return error;
}
int adreno_gen6_active(adreno_exec*exec,bool active){
	const adreno_exec_config*cfg=exec->config;
	unsigned level=active?cfg->gx_count-1U:1U;
	uint32_t result;
	int error;
	if((error=adreno_write(exec,0x1cbfcU,0U))||
		(error=adreno_write(exec,0x1cbfdU,(3U<<28)|level))||
		(error=adreno_write(exec,0x1cbfeU,0xffU))||
		(error=oob(exec,23U,31U,31U,true))||
		(error=oob(exec,23U,31U,31U,false))||
		(error=adreno_read(exec,0x1cbffU,&result)))return error;
	if(result)return EIO;
	exec->active_gx=level,exec->active_bw=0xffU;
	return 0;
}
static int rpmh_init(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	static const adreno_reg rsc[]={
		{4U,BIT(24)},{0xbU,1U},{0xeU,0U},{0xdU,0U},{0x10U,0U},{0xfU,0U},
		{0x12U,0x80000000U},{0x11U,0U},{0x100U,0U},
		{8U,0x4520U},{9U,0x4510U},{0xaU,0x4514U},
		{0x180U,0xa7a506a0U},{0x181U,0xa1e6a6e7U},{0x182U,0xa2e081e1U},
		{0x183U,0xe9a982e2U},{0x184U,0x0020e8a8U},
	};
	static const uint32_t sequence[]={0xfebea1e1U,0xa5a4a3a2U,0x8382a6e0U,0xbce3e284U,0x002081fcU};
	int error;
	for(unsigned i=0;i<ARRAY_SIZE(rsc);i++)
		if((error=adreno_write(exec,cfg->rscc+rsc[i].reg,rsc[i].value)))return error;
	for(unsigned i=0;i<ARRAY_SIZE(sequence);i++)
		if((error=adreno_write(exec,cfg->pdc_seq+i,sequence[i])))return error;
	for(unsigned i=0;i<2U;i++){
		uint32_t base=cfg->pdc+(i?0x15d6U:0x1572U);
		if((error=adreno_write(exec,base+1U,7U))||
			(error=adreno_write(exec,base+2U,0U))||
			(error=adreno_write(exec,base,0U)))return error;
		const uint32_t addresses[]={0x30010U,0x30000U,0x30080U};
		const uint32_t values[]={i?2U:1U,i?3U:0U,i?3U:0U};
		for(unsigned j=0;j<3U;j++){
			if((error=adreno_write(exec,base+3U+j*4U,0x10108U))||
				(error=adreno_write(exec,base+4U+j*4U,addresses[j]))||
				(error=adreno_write(exec,base+5U+j*4U,values[j])))return error;
		}
	}
	if((error=adreno_write(exec,cfg->pdc+0x1148U,0U)))return error;
	return adreno_write(exec,cfg->pdc+0x1140U,0x80000001U);
}
static int firmware_write(void*context,unsigned region,size_t offset,const void*data,size_t size){
	adreno_exec*exec=context;
	if(region||offset||(size&3U)||size>32768U)return EINVAL;
	for(unsigned i=0;i<size/4U;i++){
		uint32_t word;
		memcpy(&word,(const uint8_t*)data+i*4U,4U);
		int error=adreno_write(exec,AD_GMU_ITCM+i,word);
		if(error)return error;
	}
	adreno_barrier();
	return 0;
}
static int hfi_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	uint32_t init[]={0U,0U,(uint32_t)cfg->debug.iova,(uint32_t)cfg->debug.size,1U};
	uint32_t version[]={0U,(1U<<28)|(1U<<19)|(1U<<17)},test[]={0U};
	uint32_t table[43]={0U,cfg->gx_count,cfg->cx_count};
	int error;
	for(unsigned i=0;i<cfg->gx_count;i++)table[3U+i*2U]=cfg->gx[i].vote,table[4U+i*2U]=cfg->gx[i].khz;
	for(unsigned i=0;i<cfg->cx_count;i++)table[35U+i*2U]=cfg->cx[i].vote,table[36U+i*2U]=cfg->cx[i].khz;
	if((error=adreno_hfi_command(exec,0U,init,ARRAY_SIZE(init)))||
		(error=adreno_hfi_command(exec,1U,version,ARRAY_SIZE(version)))||
		(error=adreno_hfi_command(exec,4U,table,ARRAY_SIZE(table)))||
		(error=adreno_hfi_command(exec,3U,cfg->bw_table,cfg->bw_words)))return error;
	return adreno_hfi_command(exec,5U,test,ARRAY_SIZE(test));
}
int adreno_gen6_gmu_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	uint32_t value,version;
	int error;
	#define W(r,v) do{if((error=adreno_write(exec,r,v)))return error;}while(0)
	if(exec->sleeping){
		W(AD_GMU_RSCC_REQ,BIT(1));
		if((error=adreno_poll(exec,AD_GMU_RSCC_ACK,BIT(1),BIT(1),10U))||
			(error=adreno_poll(exec,cfg->rscc+0x101U,UINT32_MAX,0U,10U)))return error;
		W(AD_GMU_RSCC_REQ,0U);
		exec->sleeping=false;
	}
	if((error=rpmh_init(exec)))return error;
	W(0x1f9ccU,1U);
	W(AD_GMU_RESET,1U);
	if((error=adreno_gmu_fw_load_legacy(cfg->firmware,cfg->firmware_size,firmware_write,exec))||
		(error=adreno_hfi_init(&exec->hfi,cfg->hfi.cpu,cfg->hfi.size,cfg->hfi.iova,false)))return error;
	W(AD_GMU_INIT_RESULT,0U);W(AD_GMU_BOOT_CONFIG,2U);
	W(AD_GMU_QTBL_ADDR,(uint32_t)cfg->hfi.iova);W(AD_GMU_QTBL_INFO,1U);
	W(AD_GMU_FENCE_RANGE,BIT(31)|(0xaU<<18)|0xa0U);W(AD_GMU_CONFIG,0x4052U);
	W(0x1f982U,cfg->chipid);
	W(0x1f900U,(uint32_t)cfg->log.iova|((uint32_t)(cfg->log.size/4096U)-1U));
	W(AD_GMU_SYS_BUS,1U);W(AD_GMU_ICACHE,1U);W(AD_GMU_DCACHE,1U);
	W(0x1f8c0U,0x9c40400U);
	if((error=adreno_read(exec,0x1f8e8U,&value)))return error;
	W(0x1f8e8U,value|0xf11U);
	W(AD_GMU_AO_CLR,UINT32_MAX);W(AD_GMU_AO_MASK,UINT32_MAX&~(BIT(0)|BIT(3)|BIT(5)));
	W(AD_GMU_INTR_CLR,UINT32_MAX);W(AD_GMU_INTR_MASK,UINT32_MAX&~BIT(23));
	W(0x1f901U,0U);
	if((error=adreno_read(exec,AD_GMU_DTCM+0xff8U,&version)))return error;
	adreno_barrier();W(AD_GMU_RESET,0U);
	exec->firmware_started=true;
	if((error=adreno_poll(exec,AD_GMU_INIT_RESULT,version<=0x20010004U?UINT32_MAX:0x1ffU,
		version<=0x20010004U?0xbabefaceU:0x100U,100U)))return error;
	W(A6_GMU_BOOT,0U);
	value=cfg->gx[cfg->gx_count-1U].vote;
	W(A6_GMU_GX_VOTE,value&255U);W(A6_GMU_MX_VOTE,(value>>8)&255U);
	if((error=oob(exec,22U,30U,30U,true)))return error;
	W(A6_GMU_SPTP,0x778000U);
	if((error=adreno_poll(exec,A6_GMU_POWER,0x38U,0x28U,10U)))return error;
	W(AD_GMU_HFI_INIT,1U);
	if((error=adreno_poll(exec,AD_GMU_HFI_STATUS,1U,1U,10U))||
		(error=hfi_start(exec)))return error;
	#undef W
	return adreno_gen6_active(exec,true);
}
int adreno_gen6_gmu_stop(adreno_exec*exec,bool force){
	uint32_t value,power=BIT(6);
	int error,first=0;
	if(!exec->power_on)return 0;
	#define TRY(x) do{error=(x);if(error){if(!force)return error;if(!first)first=error;}}while(0)
	TRY(adreno_read(exec,A6_GMU_POWER,&power));
	if(!(power&BIT(6))){
		TRY(adreno_write(exec,A6_RBBM_INT_MASK,0U));
		if(force)TRY(adreno_write(exec,A6_CP_SQE_CNTL,3U));
	}
	if(exec->firmware_started&&!force){
		if(exec->oob)TRY(adreno_gen6_oob(exec,false));
		TRY(adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U));
		TRY(adreno_write(exec,0x1f840U,0U));
		TRY(adreno_read(exec,0x24403U,&value));
		TRY(adreno_write(exec,0x24403U,value|BIT(11)));
		TRY(adreno_write(exec,A6_GMU_SPTP,0x778001U));
		TRY(adreno_poll(exec,A6_GMU_POWER,BIT(2),BIT(2),10U));
		TRY(adreno_write(exec,A6_GMU_BOOT,1U));
		TRY(oob(exec,22U,30U,30U,true));TRY(oob(exec,22U,30U,30U,false));
		TRY(adreno_poll(exec,0x1f8ecU,UINT32_MAX,0xfU,100U));
	}
	TRY(adreno_write(exec,AD_GMU_FENCE_CTRL,0U));
	TRY(adreno_write(exec,AD_GMU_INTR_MASK,UINT32_MAX));
	TRY(adreno_write(exec,AD_GMU_AO_MASK,UINT32_MAX));
	TRY(adreno_write(exec,AD_GMU_RESET,1U));
	if(force)TRY(exec->config->ops->reset(exec->config->context));
	if(exec->firmware_started){
		TRY(adreno_write(exec,AD_GMU_RSCC_REQ,1U));
		TRY(adreno_poll(exec,exec->config->rscc+4U,BIT(16),BIT(16),10U));
		exec->sleeping=!error;
		TRY(adreno_write(exec,AD_GMU_RSCC_REQ,0U));
	}
	TRY(adreno_write(exec,0x3080U,0xfU));
	TRY(adreno_poll(exec,0x3081U,0xfU,0xfU,10U));
	TRY(adreno_write(exec,0x3080U,0U));
	exec->firmware_started=false,exec->oob=false;
	#undef TRY
	return first;
}
bool adreno_gen6_gmu_irq(adreno_exec*exec,bool hfi){
	uint32_t status;
	if(__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return true;
	if(adreno_read(exec,hfi?AD_GMU_INTR_INFO:AD_GMU_AO_STATUS,&status)||!status)return false;
	(void)adreno_write(exec,hfi?AD_GMU_INTR_CLR:AD_GMU_AO_CLR,status);
	if(status&(hfi?BIT(23):(BIT(0)|BIT(3)|BIT(5)))){
		(void)adreno_write(exec,exec->config->info->backend->int_mask,0U);
		(void)adreno_write(exec,AD_GMU_INTR_MASK,UINT32_MAX);
		(void)adreno_write(exec,AD_GMU_AO_MASK,UINT32_MAX);
		__atomic_store_n(&exec->irq_error,EIO,__ATOMIC_RELEASE);
		log_error("adreno: GMU %s fault IRQ %#x",hfi?"HFI":"AO",status);
	}
	return true;
}
void adreno_gen6_fault_state(adreno_exec*exec){
	uint32_t status,opcode,rptr,power;
	if(!exec||__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)||
		exec->state!=ADRENO_EXEC_RUNNING||!exec->power_on||!exec->firmware_started)return;
	if(adreno_read(exec,A6_GMU_POWER,&power)||power&BIT(6))return;
	if(!adreno_read(exec,0x823U,&status)&&(status&BIT(0))&&
		!adreno_write(exec,0x908U,1U)&&!adreno_read(exec,0x909U,&opcode))
		log_error("Adreno CP_OPCODE_ERROR status %#x SQE_STAT[1] %#x",status,opcode);
	const uint32_t regs[]={0x201U,0x210U,0x821U,0x823U,0x824U,
		AD_CP_RPTR,AD_CP_WPTR,0x928U,0x929U,0x92aU,0x92bU,0x92cU,0x92dU,
		AD_GMU_INIT_RESULT,AD_GMU_CONFIG,AD_GMU_AO_STATUS,
		AD_GMU_INTR_INFO,A6_GMU_POWER,AD_GMU_BUSY,0x1cbffU};
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++){
		uint32_t value;
		if(!adreno_read(exec,regs[i],&value))log_error("Adreno fault register %#x = %#x",regs[i],value);
	}
	const uint32_t state[]={
		0xe00U,0xe01U,0xe05U,0xe06U,0xe07U,0xe08U,0xe09U,0xe0aU,
		0xe0bU,0xe0cU,0xe0dU,0xe0eU,0xe17U,0xe18U,0xe19U,
		0xae01U,0xae02U,0xb600U,0xb601U,0xb604U,0xb180U,0xb181U,
		0xa9b0U,0xa9b1U,0xa9b4U,0xa9b5U,0xa9bbU,0xa9bcU,
		0xa9e2U,0xa9e3U,0xa9e6U,0xa9e7U,0xa9e8U,0xa9e9U,
		0xa9eaU,0xa9ebU,0xa9ecU,0xa9edU,0xa9eeU,0xa9efU,
		0xa9f0U,0xa9f1U,0xa9f2U,0xa9f3U,0xaa00U,0xb980U,
		0xb987U,0xb997U,0xb998U,0x8e04U,0x8e07U,0x8e08U,
		0x8400U,0x8405U,0x8406U,0x8c00U,0x8c17U,0x8c18U,
		0x8c19U,0x8c1aU,0xb4c0U,0xb4c1U,0xb4c2U,0xb4c3U,0xb4c4U,
	};
	uint32_t values[ARRAY_SIZE(state)];
	int error=adreno_gen6_snapshot(exec,state,values,ARRAY_SIZE(state));
	if(error)log_error("Adreno fault snapshot: %s",strerror(error));
	else for(unsigned i=0;i<ARRAY_SIZE(state);i++)
		log_error("Adreno fault state %#x = %#x",state[i],values[i]);
	const adreno_mem*ring=&exec->config->ring;
	unsigned size=ring->size/4U;
	if(ring->cpu&&size>=16U&&!adreno_read(exec,AD_CP_RPTR,&rptr)&&rptr<size){
		const volatile uint32_t*words=ring->cpu;
		for(unsigned i=0;i<16U;i++){
			unsigned index=(rptr+size-8U+i)%size;
			log_error("Adreno fault ring %#"FMT_H64" = %#x",ring->iova+index*4U,words[index]);
		}
	}
}
