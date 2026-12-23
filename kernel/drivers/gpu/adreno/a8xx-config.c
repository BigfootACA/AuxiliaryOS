/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"
#include"platform.h"
#include<libfdt.h>

const adreno_reg adreno_gen8_gbif[6]={
	{0x3c03U,0x71e20U},{0x3c04U,0x71e20U},
	{0x3c05U,0x71e20U},{0x3c06U,0x71e20U},
	{AD_GBIF_CONFIG,0x20023000U},{AD_GMU_QOS,0x33U},
};
int adreno_gen8_bandwidths(const adreno_dt_level*table,unsigned entries,
	uint32_t*bandwidth,unsigned capacity,unsigned*count){
	unsigned used=1;
	if(!table||!bandwidth||!count||!entries)return EINVAL;
	if(!capacity)return E2BIG;
	bandwidth[0]=0;
	for(unsigned i=0;i<entries;i++){
		unsigned j;
		if(!table[i].bandwidth)continue;
		for(j=1;j<used;j++)if(bandwidth[j]==table[i].bandwidth)break;
		if(j==used){
			if(used>=capacity)return E2BIG;
			bandwidth[used++]=table[i].bandwidth;
		}
	}
	for(unsigned i=1;i<used;i++)for(unsigned j=i+1;j<used;j++)if(bandwidth[j]<bandwidth[i]){
		uint32_t swap=bandwidth[i];bandwidth[i]=bandwidth[j],bandwidth[j]=swap;
	}
	*count=used;
	return used>1U?0:ENOTSUP;
}
static const fdt32_t*property(adreno_exec*exec,const char*name,unsigned stride,unsigned*count){
	int bytes=0;
	const fdt32_t*data=fdt_getprop(exec->config->info->registers,0,name,&bytes);
	*count=data&&bytes>0&&!(bytes%(stride*sizeof(*data)))?(unsigned)bytes/(stride*sizeof(*data)):0U;
	return *count?data:NULL;
}
int adreno_gen8_config_valid(const adreno_info*info){
	if(!info||!info->registers||fdt_check_header(info->registers)||!info->rscc_sleep)return EINVAL;
	const char*names[]={"init","protect","pwrup"};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		int bytes=0;
		if(!fdt_getprop(info->registers,0,names[i],&bytes)||bytes<=0||bytes%4)return EINVAL;
		if(!i&&bytes%12)return EINVAL;
		if(i==1U&&bytes>64U*4U)return E2BIG;
		if(i==2U&&bytes>255U*4U)return E2BIG;
	}
	int bytes=0;
	if(!fdt_getprop(info->registers,0,"gmem-protect",&bytes)||bytes!=4)return EINVAL;
	return 0;
}
int adreno_gen8_init(adreno_exec*exec){
	unsigned count,spans;
	const fdt32_t*init=property(exec,"init",3U,&count);
	const fdt32_t*protect=property(exec,"protect",1U,&spans);
	int error;
	if(!init||!protect)return EINVAL;
	#define W(r,v) do{if((error=adreno_write(exec,r,v)))return error;}while(0)
	for(unsigned pipe=0;pipe<=7U;pipe++){
		if(pipe==3U)continue;
		W(AD_CP_APERTURE,pipe<<12);
		for(unsigned i=0;i<count;i++)
			if(fdt32_to_cpu(init[i*3U+2U])&BIT(pipe))
				W(fdt32_to_cpu(init[i*3U]),fdt32_to_cpu(init[i*3U+1U]));
		if(!pipe)continue;
		W(0x84dU,pipe==1U?0x6fU:15U);
		W(0x8b8U,0x07e83f7fU);
		W(0x8b4U,0x0000077fU);
		if(pipe>2U)continue;
		W(0x84eU,0xffff000bU);
		W(0x8afU,fdt32_to_cpu(protect[spans-1U]));
	}
	W(AD_CP_APERTURE,0U);
	for(unsigned i=0;i<spans;i++)W(0x850U+i,fdt32_to_cpu(protect[i]));
	unsigned tail_count;
	const fdt32_t*tail=property(exec,"protect-tail",1U,&tail_count);
	if(tail&&tail_count==1U)W(fdt32_to_cpu(*tail),fdt32_to_cpu(protect[spans-1U]));
	W(0x8b6U,0x007f007fU);
	for(unsigned i=0;i<4U;i++){
		uint32_t reg=i<2U?0xe06U+i*2U:0xf04U+(i-2U)*2U;
		if((error=adreno_write64(exec,reg,UINT64_C(0x1fffffffff000))))return error;
	}
	if((error=adreno_write64(exec,0xf08U,0x4000000U)))return error;
	if((error=adreno_write64(exec,0xae10U,0x4000000U)))return error;
	#undef W
	return 0;
}
int adreno_gen8_nonsecure(adreno_exec*exec){
	unsigned count;
	const fdt32_t*value=property(exec,"gmem-protect",1U,&count);
	if(!value||count!=1U)return EINVAL;
	int error=adreno_write(exec,AD_CP_APERTURE,1U<<12);
	if(!error)error=adreno_write(exec,0x8e09U,fdt32_to_cpu(*value));
	int clear=adreno_write(exec,AD_CP_APERTURE,0U);
	return error?:clear;
}
int adreno_gen8_pwrup(adreno_exec*exec){
	unsigned count;
	const fdt32_t*regs=property(exec,"pwrup",1U,&count);
	uint32_t*list=exec->config->pwrup.cpu;
	int error;
	if(!regs||!list||exec->config->pwrup.size<16U+(size_t)count*8U)return ERANGE;
	memzero(list,exec->config->pwrup.size);
	list[3]=count<<8;
	for(unsigned i=0;i<count;i++){
		uint32_t reg=fdt32_to_cpu(regs[i]),value;
		if((error=adreno_read(exec,reg,&value)))return error;
		list[4U+i*2U]=reg,list[5U+i*2U]=value;
	}
	adreno_barrier();
	return 0;
}
int adreno_gen8_hwcg(adreno_exec*exec){
	unsigned count;
	const fdt32_t*pc=property(exec,"cgc-pc",1U,&count);
	int error;
	#define W(r,v) do{if((error=adreno_write(exec,r,v)))return error;}while(0)
	if(pc&&count==1U)W(AD_RBBM_CGC_PC,fdt32_to_cpu(*pc));
	W(AD_GMU_CGC_MODE,0U);
	W(AD_GMU_CGC_DELAY,0x110111U);
	W(AD_GMU_CGC_HYST,0x55555U);
	W(AD_RBBM_CLOCK_CNTL,1U);
	W(AD_RBBM_CGC_LOAD,1U);
	W(AD_RBBM_CGC_TRIG,1U);
	if((error=adreno_poll(exec,AD_RBBM_CGC_STATUS,BIT(0),BIT(0),10U)))return error;
	W(AD_RBBM_CLOCK_CNTL,0U);
	#undef W
	return 0;
}
