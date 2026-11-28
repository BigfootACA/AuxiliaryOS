/* SPDX-License-Identifier: GPL-2.0-only */

#include"gunyah-private.h"
#include<call.h>
#include<smccc.h>
#include<errno.h>

#define GH_CALL(id) ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,ARM_SMCCC_OWNER_VENDOR_HYP,id)

static bool vendor_uid(const arm_smccc_res*uid){
	return (uint32_t)uid->a0==0xcd8fd5c1U&&(uint32_t)uid->a1==0xdb5f53a4U&&
		(uint32_t)uid->a2==0x36ce6592U&&(uint32_t)uid->a3==0x145f3d67U;
}

static int decode(gh_ident*ident,uint64_t api,const uint64_t features[3]){
	if(!ident||!features)return EINVAL;
	if((api&0x3fff)!=1||!(api&BIT(15))||(api&BIT(14))||
		!(features[0]&GH_HYP_FEATURE_MSGQ))return ENOTSUP;
	*ident=(gh_ident){.api=api,.features={features[0],features[1],features[2]},
		.entry=GH_ENTRY_SMCCC};
	return 0;
}

static int identify(gh_ident*ident){
	if(!ident)return EINVAL;
	arm_call_method method=arm_smccc_1_1_get_conduit();
	if(method!=arm_call_method_smc&&method!=arm_call_method_hvc)return ENODEV;
	arm_smccc_res uid={0};
	bool used_hvc=method==arm_call_method_hvc;
	if(method==arm_call_method_smc)
		arm_smccc_smc(0x8600ff01U,0,0,0,0,0,0,0,&uid);
	if(method==arm_call_method_hvc||!vendor_uid(&uid)){
		arm_smccc_hvc(0x8600ff01U,0,0,0,0,0,0,0,&uid);
		used_hvc=true;
	}
	if(!vendor_uid(&uid))return ENODEV;
	if(used_hvc)method=arm_call_method_hvc;
	arm_smccc_1_2_regs args={.a0=GH_CALL(0x8000)},res={0};
	if(method==arm_call_method_smc)arm_smccc_1_2_smc(&args,&res);
	else arm_smccc_1_2_hvc(&args,&res);
	uint64_t features[]={res.a1,res.a2,res.a3};
	int result=decode(ident,res.a0,features);
	if(!result)ident->conduit=method;
	return result;
}

static int call_smccc(arm_call_method method,const arm_smccc_1_2_regs*args,
	arm_smccc_1_2_regs*res){
	if(method==arm_call_method_smc)arm_smccc_1_2_smc(args,res);
	else if(method==arm_call_method_hvc)arm_smccc_1_2_hvc(args,res);
	else return EINVAL;
	return 0;
}

static int send(const gh_ident*ident,uint64_t cap,const void*packet,size_t length,
	bool push,gh_hyp_status*status){
	if(status)*status=(gh_hyp_status){0};
	if(!ident||ident->entry!=GH_ENTRY_SMCCC||!packet||!length||
		length>GH_RM_PACKET_SIZE||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={.a0=GH_CALL(0x801b),.a1=cap,.a2=length,
		.a3=(uintptr_t)packet,.a4=push?1:0},res={0};
	int result=call_smccc(ident->conduit,&args,&res);
	if(result)return result;
	if(status)*status=(gh_hyp_status){.raw=res.a0,.valid=true,
		.queue_ready=res.a0==0&&!!res.a1};
	return res.a0==GH_HYP_ERROR_MSGQ_FULL?EAGAIN:gh_hyp_error(res.a0);
}

static int recv(const gh_ident*ident,uint64_t cap,void*packet,size_t*length,
	gh_hyp_status*status){
	if(status)*status=(gh_hyp_status){0};
	if(!ident||ident->entry!=GH_ENTRY_SMCCC||!packet||!length||!*length||
		*length>GH_RM_PACKET_SIZE||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={.a0=GH_CALL(0x801c),.a1=cap,.a2=(uintptr_t)packet,
		.a3=*length},res={0};
	int result=call_smccc(ident->conduit,&args,&res);
	if(result)return result;
	if(status)*status=(gh_hyp_status){.raw=res.a0,.valid=true,
		.queue_ready=res.a0==0&&!!res.a2};
	if(res.a0==GH_HYP_ERROR_MSGQ_EMPTY)return EAGAIN;
	result=gh_hyp_error(res.a0);
	if(result)return result;
	if(res.a1>*length)return EPROTO;
	*length=res.a1;
	return 0;
}

static int run(const gh_ident*ident,uint64_t cap,const uint64_t resume[3],
	gh_run_reply*reply){
	if(!ident||ident->entry!=GH_ENTRY_SMCCC||!resume||!reply||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={.a0=GH_CALL(0x8065),.a1=cap,.a2=resume[0],
		.a3=resume[1],.a4=resume[2]},res={0};
	int result=call_smccc(ident->conduit,&args,&res);
	if(result)return result;
	result=gh_hyp_error(res.a0);
	if(!result)*reply=(gh_run_reply){.state=res.a1,.data={res.a2,res.a3,res.a4}};
	return result;
}

static int bell(const gh_ident*ident,uint64_t cap,uint64_t flags){
	if(!ident||ident->entry!=GH_ENTRY_SMCCC||!flags||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={.a0=GH_CALL(0x8012),.a1=cap,.a2=flags},res={0};
	int result=call_smccc(ident->conduit,&args,&res);
	return result?:gh_hyp_error(res.a0);
}

static int find_info(const gh_ident*ident,uint64_t*address,size_t*size){
	if(!ident||ident->entry!=GH_ENTRY_SMCCC||!address||!size)return EINVAL;
	arm_smccc_1_2_regs args={.a0=GH_CALL(0x806a)},res={0};
	int result=call_smccc(ident->conduit,&args,&res);
	if(result)return result;
	result=gh_hyp_error(res.a0);
	if(result)return result;
	if(!res.a1||!res.a2||res.a2>1024*1024||res.a1>UINT64_MAX-res.a2)return EPROTO;
	*address=res.a1;*size=res.a2;
	return 0;
}

const gh_hcall_ops gh_hcall_smccc_ops={
	.entry=GH_ENTRY_SMCCC,.identify=identify,.send=send,.recv=recv,
	.run=run,.bell=bell,.find_info=find_info,
};
