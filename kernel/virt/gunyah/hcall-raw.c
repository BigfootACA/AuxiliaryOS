/* SPDX-License-Identifier: GPL-2.0-only */

#include"gunyah-private.h"
#include<call.h>
#include<smccc.h>
#include<errno.h>

#define RAW_CALL(_name,_id) \
static void _name(arm_smccc_1_2_regs*args,arm_smccc_1_2_regs*res){ \
	register uint64_t x0 asm("x0")=args->a0; \
	register uint64_t x1 asm("x1")=args->a1; \
	register uint64_t x2 asm("x2")=args->a2; \
	register uint64_t x3 asm("x3")=args->a3; \
	register uint64_t x4 asm("x4")=args->a4; \
	register uint64_t x5 asm("x5")=args->a5; \
	register uint64_t x6 asm("x6")=0; \
	register uint64_t x7 asm("x7")=0; \
	asm volatile("hvc %8" \
		:"+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3),"+r"(x4),"+r"(x5),"+r"(x6),"+r"(x7) \
		:"i"(_id) \
		:"x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","x18","cc","memory"); \
	*res=(arm_smccc_1_2_regs){.a0=x0,.a1=x1,.a2=x2,.a3=x3,.a4=x4,.a5=x5,.a6=x6,.a7=x7}; \
}

RAW_CALL(raw_identify,0x6000)
RAW_CALL(raw_send,0x601b)
RAW_CALL(raw_recv,0x601c)
RAW_CALL(raw_run,0x6065)
RAW_CALL(raw_bell,0x6012)

static bool downstream_uid(const arm_smccc_res*uid){
	bool first=uid->a0==0x19bd54bdU&&uid->a1==0x0b37571bU&&
		uid->a2==0x946f609bU&&uid->a3==0x54539de6U;
	bool second=uid->a0==0xbd54bd19U&&uid->a1==0x1b57370bU&&
		uid->a2==0x9b606f94U&&uid->a3==0xe69d5354U;
	return first||second;
}

static int identify(gh_ident*ident){
	if(!ident||arm_smccc_1_1_get_conduit()!=arm_call_method_smc)return ENODEV;
	arm_smccc_res uid={0};
	arm_smccc_smc(0x86003f01U,0,0,0,0,0,0,0,&uid);
	if(!downstream_uid(&uid))return ENODEV;
	arm_smccc_1_2_regs args={0},res={0};
	raw_identify(&args,&res);
	if((res.a0&0x3fff)!=1||!(res.a0&BIT(15))||(res.a0&BIT(14))||
		!(res.a1&GH_HYP_FEATURE_MSGQ))return ENOTSUP;
	*ident=(gh_ident){.api=res.a0,.features={res.a1,res.a2,res.a3},.entry=GH_ENTRY_RAW};
	return 0;
}

static int send(const gh_ident*ident,uint64_t cap,const void*packet,size_t length,
	bool push,gh_hyp_status*status){
	if(status)*status=(gh_hyp_status){0};
	if(!ident||ident->entry!=GH_ENTRY_RAW||!packet||!length||length>GH_RM_PACKET_SIZE||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={.a0=cap,.a1=length,.a2=(uintptr_t)packet,.a3=push?1:0},res={0};
	raw_send(&args,&res);
	if(status)*status=(gh_hyp_status){.raw=res.a0,.valid=true,.queue_ready=res.a0==0&&!!res.a1};
	return res.a0==GH_HYP_ERROR_MSGQ_FULL?EAGAIN:gh_hyp_error(res.a0);
}

static int recv(const gh_ident*ident,uint64_t cap,void*packet,size_t*length,
	gh_hyp_status*status){
	if(status)*status=(gh_hyp_status){0};
	if(!ident||ident->entry!=GH_ENTRY_RAW||!packet||!length||!*length||*length>GH_RM_PACKET_SIZE||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={.a0=cap,.a1=(uintptr_t)packet,.a2=*length},res={0};
	raw_recv(&args,&res);
	if(status)*status=(gh_hyp_status){.raw=res.a0,.valid=true,.queue_ready=res.a0==0&&!!res.a2};
	if(res.a0==GH_HYP_ERROR_MSGQ_EMPTY)return EAGAIN;
	int result=gh_hyp_error(res.a0);
	if(result)return result;
	if(res.a1>*length)return EPROTO;
	*length=res.a1;
	return 0;
}

static int run(const gh_ident*ident,uint64_t cap,const uint64_t resume[3],gh_run_reply*reply){
	if(!ident||ident->entry!=GH_ENTRY_RAW||!resume||!reply||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={.a0=cap,.a1=resume[0],.a2=resume[1],.a3=resume[2]},res={0};
	raw_run(&args,&res);
	int result=gh_hyp_error(res.a0);
	if(!result)*reply=(gh_run_reply){.state=res.a1,.data={res.a3,res.a4,res.a5}};
	return result;
}

static int bell(const gh_ident*ident,uint64_t cap,uint64_t flags){
	if(!ident||ident->entry!=GH_ENTRY_RAW||!flags||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={.a0=cap,.a1=flags},res={0};
	raw_bell(&args,&res);
	return gh_hyp_error(res.a0);
}

const gh_hcall_ops gh_hcall_raw_ops={
	.entry=GH_ENTRY_RAW,.identify=identify,.send=send,.recv=recv,.run=run,.bell=bell,
};
