/* SPDX-License-Identifier: GPL-2.0-only */

#include"exec.h"
#include<crc.h>
#include<kernel/core/irq.h>

/* Linux a8xx_catalog.c; pipe masks use the hardware aperture IDs. */
typedef struct setting{uint32_t reg,value,pipes;}setting;
const adreno_reg adreno_a830_gbif[6]={
	{0x3c03U,0x71e20U},{0x3c04U,0x71e20U},
	{0x3c05U,0x71e20U},{0x3c06U,0x71e20U},
	{AD_GBIF_CONFIG,0x20023000U},{AD_GMU_QOS,0x33U},
};
static const setting noncontext[]={
	{0x814U,0x101U,1U},{0x8702U,0x800U,6U},{0x9e0aU,1U,6U},
	{0x9e0dU,0x10010000U,6U},{0x9e64U,2U,6U},{0x9e50U,3U,6U},
	{0x9f20U,0x200U,6U},{0x9e22U,0x400000U,6U},{0x9e23U,0x500050U,6U},
	{0xe12U,0x10240e0U,1U},{8U,0x22122212U,1U},
	{0x8e07U,0x68U,2U},{0x8e06U,0x2200U,2U},
	{0x8f01U,7U,2U},{0x8f02U,0x4000U,2U},
	{0x440U,1U,1U},{0x5ecU,1U,1U},{0x10U,0x30U,1U},
	{0x11U,0x30U,1U},{0x9dU,0x40U,1U},{0xae0fU,0x3fU,1U},
	{0xae08U,BIT(26)|BIT(30),1U},{0xae09U,BIT(22)|BIT(23),1U},
	{0xae0aU,0x300000U,1U},{0xae6bU,0x80U,1U},
	{0xb600U,0x10000000U,1U},{0xb602U,0x4000724U,1U},
	{0xe01U,0x80000U,1U},{0xf01U,0x1000U,1U},{0xf02U,0x800U,1U},
	{0xe16U,BIT(8),1U},{0xe10U,0x20U,1U},
	{0xa600U,0x8000U,6U},{0xa639U,0x500050U,6U},
	{0xa63aU,0x600060U,6U},{0xa63bU,0x200020U,6U},
	{0xa63cU,0x100020U,6U},{0x9741U,1U,6U},{0xdf0U,BIT(11),1U},
};
#define RO(r,n) (((n)<<18)|(r))
#define NO(r,n) (BIT(31)|RO(r,n))
static const uint32_t protect[]={
	RO(0U,0x3a3U),RO(0x3b4U,0x8bU),NO(0x440U,0x1fU),
	RO(0x580U,0x5fU),NO(0x5e0U,0x11fU),RO(0x74aU,5U),
	RO(0x759U,0x26U),RO(0x789U,0U),RO(0x78cU,0x13U),
	NO(0x800U,0x29U),NO(0x837U,0xafU),RO(0x8e7U,0xc9U),
	NO(0x8ecU,0xc3U),NO(0x9b1U,0x250U),RO(0xce0U,1U),
	RO(0xdf0U,0U),NO(0xdf1U,0U),NO(0xe01U,0U),NO(0xe03U,0x1fffU),
	NO(0x3c00U,0xc5U),RO(0x3cc6U,0x1fffU),NO(0x8600U,0x1ffU),
	NO(0x8e00U,0xffU),RO(0x8f00U,0U),NO(0x8f01U,0x1beU),
	NO(0x9600U,0x1ffU),RO(0x981aU,0x2e5U),NO(0x9e00U,0x1ffU),
	NO(0xa600U,0x1ffU),NO(0xae00U,0U),NO(0xae02U,4U),
	NO(0xae08U,6U),NO(0xae10U,0x36fU),NO(0xb600U,0x1fffU),
	NO(0xdc00U,0x1fffU),RO(0xfc00U,0x1fffU),NO(0x18400U,0x3fU),
	RO(0x18440U,0x13fU),NO(0x18580U,0x1fffU),NO(0x1b400U,0x1fffU),
	NO(0x1f400U,0x477U),RO(0x1f878U,0x787U),NO(0x1f930U,0x329U),
	NO(0x20000U,0x1fffU),NO(0x27800U,0x7fU),RO(0x27880U,0x381U),
	NO(0x27882U,1U),NO(0x27c02U,0U),
};

int adreno_a830_init(adreno_exec*exec){
	static const setting common[]={
		{0xf803U,0U,1U},{0xf800U,0U,1U},{0xf801U,0U,1U},{0xf802U,0U,1U},
		{0xe11U,0x81U,1U},{0x2fU,BIT(30)|0xcfffffU,1U},{0x58fU,BIT(30),1U},
		/* UBWC 5.0, highest bank bit 16, level 2/3 swizzling enabled. */
		{0x8700U,0x60U,6U},{0x8e08U,6U,2U},{0x8f00U,0x20006U,2U},
		{0xae02U,0x26U,1U},{0xb604U,6U,1U},
	};
	static const uint32_t ranges[]={0xe06U,0xe08U,0xf04U,0xf06U};
	int error;
	#define W(r,v) do{if((error=adreno_write(exec,r,v)))return error;}while(0)
	for(unsigned pipe=0;pipe<=7U;pipe++){
		if(pipe==3U)continue;
		W(AD_CP_APERTURE,pipe<<12);
		for(unsigned i=0;i<ARRAY_SIZE(noncontext);i++)
			if(noncontext[i].pipes&BIT(pipe))W(noncontext[i].reg,noncontext[i].value);
		for(unsigned i=0;i<ARRAY_SIZE(common);i++)
			if(common[i].pipes&BIT(pipe))W(common[i].reg,common[i].value);
		if(!pipe)continue;
		W(0x84dU,pipe==1U?0x6fU:15U);
		W(0x8b8U,0x07e83f7fU);
		W(0x8b4U,0x0000077fU);
		if(pipe>2U)continue;
		W(0x84eU,0xffff000bU);
		W(0x8afU,protect[ARRAY_SIZE(protect)-1U]);
	}
	W(AD_CP_APERTURE,0U);
	for(unsigned i=0;i<ARRAY_SIZE(protect);i++)W(0x850U+i,protect[i]);
	W(0x88fU,protect[ARRAY_SIZE(protect)-1U]);
	W(0x8b6U,0x007f007fU);
	for(unsigned i=0;i<ARRAY_SIZE(ranges);i++)
		if((error=adreno_write64(exec,ranges[i],UINT64_C(0x1fffffffff000))))return error;
	if((error=adreno_write64(exec,0xf08U,0x4000000U)))return error;
	if((error=adreno_write64(exec,0xae10U,0x4000000U)))return error;
	#undef W
	return 0;
}
int adreno_a830_nonsecure(adreno_exec*exec){
	int error=adreno_write(exec,AD_CP_APERTURE,1U<<12);
	if(!error)error=adreno_write(exec,0x8e09U,0xc000000U);
	int clear=adreno_write(exec,AD_CP_APERTURE,0U);
	return error?:clear;
}
int adreno_a830_pwrup(adreno_exec*exec){
	static const uint32_t regs[]={
		0xe01U,0xe10U,0xe12U,0xe04U,0xf01U,0xf02U,0xf08U,0xf09U,0xf0aU,0xf0bU,
		0xf06U,0xf07U,0xf04U,0xf05U,0xe16U,0xe06U,0xe07U,0xe08U,0xe09U,0xe11U,
		0xdf0U,0x8f00U,0xae6bU,0xae10U,0xae11U,0xae6dU,0xb604U,0xb600U,0xb602U,
		0xb607U,0xb608U,0xb609U,0xb60aU,0xb60bU,0xb60cU,0xb60dU,0xb60eU,0xb60fU,
		0xb610U,0xb611U,0xb612U,0xb613U,0xb614U,0xb615U,0xb616U,0xb617U,0xb618U,
		0xb619U,
	};
	uint32_t*list=exec->config->pwrup.cpu;
	int error;
	if(!list||exec->config->pwrup.size<16U+ARRAY_SIZE(regs)*8U)return ERANGE;
	memzero(list,exec->config->pwrup.size);
	list[3]=ARRAY_SIZE(regs)<<8;
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++){
		uint32_t value;
		if((error=adreno_read(exec,regs[i],&value))!=0)return error;
		list[4U+i*2U]=regs[i],list[5U+i*2U]=value;
	}
	adreno_barrier();
	return 0;
}
int adreno_a830_hwcg(adreno_exec*exec){
	int error;
	#define W(r,v) do{if((error=adreno_write(exec,r,v)))return error;}while(0)
	W(AD_RBBM_CGC_PC,0x702U);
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

static void cpu_buffer_state(adreno_exec*exec){
#if defined(__aarch64__)
	uint64_t saved,par,mair,el;
	asm volatile("mrs %0,currentel":"=r"(el));
	if(el!=4U)return;
	uintn_t flags=irq_save();
	asm volatile(
		"mrs %0,par_el1\n"
		"dsb sy\n"
		"at s1e1r,%3\n"
		"isb\n"
		"mrs %1,par_el1\n"
		"mrs %2,mair_el1\n"
		"msr par_el1,%0\n"
		"isb"
		:"=&r"(saved),"=&r"(par),"=&r"(mair)
		:"r"((uintptr_t)exec->config->icache.cpu):"memory"
	);
	irq_restore(flags);
	log_error("GMU CPU buffer %p PAR %#llx MAIR %#llx",exec->config->icache.cpu,
		(unsigned long long)par,(unsigned long long)mair);
#else
	(void)exec;
#endif
}

static int tcm_state(adreno_exec*exec,bool data){
	uint32_t words[32];
	int error;
	if((error=adreno_write(exec,AD_CX_TCM_ADDR,BIT(31)|(data?BIT(20):0U))))return error;
	for(unsigned i=0;i<4096U;i++){
		if((error=adreno_read(exec,AD_CX_TCM_DATA,&words[i&31U])))break;
		if((i&31U)==31U)log_error("GMU %s %#x CRC %#x first %#x",data?"DTCM":"ITCM",
			(data?0x10004000U:0U)+(i-31U)*4U,crc32(words,sizeof(words)),words[0]);
	}
	(void)adreno_write(exec,AD_CX_TCM_ADDR,0U);
	return error;
}

void adreno_a830_fault_state(adreno_exec*exec){
	uint32_t power,result,config,before,after,words[4];
	uint64_t start;
	if(__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE)||
		exec->state!=ADRENO_EXEC_RUNNING||!exec->power_on||!exec->firmware_started)return;
	cpu_buffer_state(exec);
	if(adreno_read(exec,AD_GMU_PWR_STATUS,&power)||!(power&3U)||
		adreno_read(exec,AD_GMU_INIT_RESULT,&result)||(result&0xe00U)||
		adreno_read(exec,AD_GMU_CONFIG,&config)||(config&BIT(9))||
		adreno_read(exec,AD_CX_TCM_ADDR,&words[0])||
		adreno_read(exec,AD_GMU_DTCM+0xff7U,&before))return;
	if(tcm_state(exec,false)||tcm_state(exec,true))return;
	if(adreno_write(exec,AD_GMU_INTR_MASK,UINT32_MAX))return;
	adreno_barrier();
	if(adreno_write(exec,AD_GMU_CONFIG,config|BIT(9)))return;
	adreno_barrier();
	start=adreno_now(exec);
	do{
		if(adreno_read(exec,AD_GMU_DTCM+0xff7U,&after))return;
		if(after!=before)break;
		adreno_progress(exec);
	}while(adreno_now(exec)-start<1U);
	log_error("GMU NMI progress %#x -> %#x",before,after);
	if(adreno_write(exec,AD_CX_TCM_ADDR,BIT(20)|BIT(31)))return;
	for(unsigned i=0;i<4096U;i++){
		if(adreno_read(exec,AD_CX_TCM_DATA,&words[i&3U]))break;
		if(i>=3072U&&(i&3U)==3U)log_error("GMU DTCM %#x: %08x %08x %08x %08x",
			0x10004000U+(i-3U)*4U,words[0],words[1],words[2],words[3]);
	}
	(void)adreno_write(exec,AD_CX_TCM_ADDR,0U);
}
