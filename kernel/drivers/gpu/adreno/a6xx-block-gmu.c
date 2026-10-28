/* SPDX-License-Identifier: GPL-2.0-only */
#include"a6xx.h"

static int rpmh_init(adreno_exec*exec){
	static const adreno_reg regs[]={
		{4U,BIT(24)},{0xbU,1U},{0xeU,0U},{0xdU,0U},{0x10U,0U},{0xfU,0U},
		{0x12U,0x80000000U},{0x11U,0U},{0x100U,0U},
		{8U,0x4520U},{9U,0x4510U},{0xaU,0x4514U},
		{0x180U,0xeaaae5a0U},{0x181U,0xe1a1ebabU},{0x182U,0xa2e0a581U},
		{0x183U,0xecac82e2U},{0x184U,0x0020edadU},
	};
	const adreno_exec_config*cfg=exec->config;
	int error;
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++)
		if((error=adreno_write(exec,cfg->rscc+regs[i].reg,regs[i].value)))return error;
	if((error=adreno_write(exec,cfg->pdc+0x1148U,0U)))return error;
	return adreno_write(exec,cfg->pdc+0x1140U,0x80000001U);
}
static int hfi_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	uint32_t table[59]={0U,cfg->gx_count,cfg->cx_count},core[]={0U,0U},start[]={0U};
	int error;
	for(unsigned i=0;i<cfg->gx_count;i++){
		table[3U+i*3U]=cfg->gx[i].vote;
		table[4U+i*3U]=UINT32_MAX;
		table[5U+i*3U]=cfg->gx[i].khz;
	}
	for(unsigned i=0;i<cfg->cx_count;i++)
		table[51U+i*2U]=cfg->cx[i].vote,table[52U+i*2U]=cfg->cx[i].khz;
	if((error=adreno_hfi_command(exec,4U,table,ARRAY_SIZE(table)))||
		(error=adreno_hfi_command(exec,3U,cfg->bw_table,cfg->bw_words))||
		(error=adreno_hfi_command(exec,14U,core,ARRAY_SIZE(core)))||
		(error=adreno_hfi_command(exec,10U,start,ARRAY_SIZE(start))))return error;
	return adreno_block_active(exec,false);
}
int adreno_gen6_block_gmu_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	uint32_t version,value;
	int error;
	#define W(r,v) do{if((error=adreno_write(exec,r,v)))return error;}while(0)
	W(0x1f8f1U,1U);W(0x1f8f0U,1U);W(0x1f9ccU,1U);
	if(exec->sleeping){
		W(AD_GMU_RSCC_REQ,BIT(1));
		if((error=adreno_poll(exec,AD_GMU_RSCC_ACK,BIT(1),BIT(1),10U))||
			(error=adreno_poll(exec,cfg->rscc+0x101U,UINT32_MAX,0U,10U)))return error;
		W(AD_GMU_RSCC_REQ,0U);
		exec->sleeping=false;
	}
	if((error=rpmh_init(exec)))return error;
	W(AD_GMU_RESET,1U);
	if((error=adreno_block_fw_load(exec))||
		(error=adreno_hfi_init(&exec->hfi,cfg->hfi.cpu,cfg->hfi.size,cfg->hfi.iova,true)))return error;
	W(AD_GMU_INIT_RESULT,0U);W(AD_GMU_BOOT_CONFIG,2U);
	W(AD_GMU_QTBL_ADDR,(uint32_t)cfg->hfi.iova);W(AD_GMU_QTBL_INFO,1U);
	W(AD_GMU_FENCE_RANGE,BIT(31)|(0xaU<<18)|0xa0U);W(AD_GMU_CONFIG,0x4052U);
	W(0x1f982U,cfg->chipid);
	W(0x1f900U,(uint32_t)cfg->log.iova|((uint32_t)(cfg->log.size/4096U)-1U));
	for(unsigned i=0;i<cfg->gbif_count;i++)W(cfg->gbif[i].reg,cfg->gbif[i].value);
	W(AD_GBIF_HALT,0U);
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
	W(AD_GMU_HFI_INIT,1U);
	if((error=adreno_poll(exec,AD_GMU_HFI_STATUS,1U,1U,10U)))return error;
	log_info("GMU firmware ready, HFI initialized");
	#undef W
	return hfi_start(exec);
}
static int halt_bus(adreno_exec*exec,bool gx){
	int error;
	if(gx){
		if((error=adreno_write(exec,0x16U,1U))||
			(error=adreno_poll(exec,0x17U,1U,1U,10U)))return error;
	}
	for(unsigned bit=0;bit<2U;bit++){
		if((error=adreno_write(exec,AD_GBIF_HALT,BIT(bit)))||
			(error=adreno_poll(exec,AD_GBIF_ACK,BIT(bit),BIT(bit),10U)))return error;
	}
	return adreno_write(exec,AD_GBIF_HALT,0U);
}
int adreno_gen6_block_gmu_stop(adreno_exec*exec,bool force){
	uint32_t slumber[]={0U,0U,0U},power=BIT(6);
	int error,first=0;
	if(!exec->power_on)return 0;
	#define TRY(x) do{error=(x);if(error){if(!force)return error;if(!first)first=error;}}while(0)
	TRY(adreno_read(exec,A6_GMU_POWER,&power));
	if(!(power&BIT(6))){
		TRY(adreno_write(exec,A6_RBBM_INT_MASK,0U));
		if(force)TRY(adreno_write(exec,A6_CP_SQE_CNTL,3U));
	}
	if(exec->firmware_started&&!force){
		if(exec->oob)TRY(adreno_block_oob(exec,false));
		TRY(adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U));
		TRY(halt_bus(exec,false));
		TRY(adreno_write(exec,0x1f840U,0U));
		TRY(adreno_hfi_command(exec,33U,slumber,ARRAY_SIZE(slumber)));
		TRY(adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U));
	}
	TRY(adreno_write(exec,0x1f8c3U,0U));
	TRY(adreno_write(exec,AD_GMU_INTR_MASK,UINT32_MAX));
	TRY(adreno_write(exec,AD_GMU_AO_MASK,UINT32_MAX));
	TRY(adreno_write(exec,AD_GMU_FENCE_CTRL,0U));
	if(force){
		if(exec->firmware_started){
			static const uint32_t status[]={0x346U,0x3eeU,0x496U,0x53eU};
			for(unsigned i=0;i<ARRAY_SIZE(status);i++)
				TRY(adreno_poll(exec,exec->config->rscc+status[i],1U,1U,10U));
		}
		TRY(adreno_write(exec,0x23b14U,7U));
	}
	TRY(adreno_write(exec,AD_GMU_RESET,1U));
	if(force){
		TRY(halt_bus(exec,!(power&BIT(6))));
		TRY(exec->config->ops->reset(exec->config->context));
	}
	if(exec->firmware_started){
		TRY(adreno_write(exec,AD_GMU_RSCC_REQ,1U));
		TRY(adreno_poll(exec,exec->config->rscc+4U,BIT(16),BIT(16),10U));
		exec->sleeping=!error;
		TRY(adreno_write(exec,AD_GMU_RSCC_REQ,0U));
	}
	exec->firmware_started=false,exec->oob=false;
	#undef TRY
	return first;
}
