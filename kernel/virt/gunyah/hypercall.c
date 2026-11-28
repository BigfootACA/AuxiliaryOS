/* SPDX-License-Identifier: GPL-2.0-only */

#include"gunyah-private.h"
#include<call.h>
#include<smccc.h>
#include<errno.h>
#include<kernel/core/log.h>

#define GH_CALL(id) ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,ARM_SMCCC_OWNER_VENDOR_HYP,id)

#define LEGACY_CALL(_name,_id) \
static void _name(arm_smccc_1_2_regs*args,arm_smccc_1_2_regs*res){ \
	register uint64_t x0 asm("x0")=args->a0; \
	register uint64_t x1 asm("x1")=args->a1; \
	register uint64_t x2 asm("x2")=args->a2; \
	register uint64_t x3 asm("x3")=args->a3; \
	register uint64_t x4 asm("x4")=args->a4; \
	register uint64_t x5 asm("x5")=0; \
	register uint64_t x6 asm("x6")=0; \
	register uint64_t x7 asm("x7")=0; \
	asm volatile("hvc %8" \
		:"+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3),"+r"(x4),"+r"(x5),"+r"(x6),"+r"(x7) \
		:"i"(_id) \
		:"x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","x18","cc","memory"); \
	*res=(arm_smccc_1_2_regs){.a0=x0,.a1=x1,.a2=x2,.a3=x3,.a4=x4,.a5=x5,.a6=x6,.a7=x7}; \
}

LEGACY_CALL(legacy_identify,0x6000)
LEGACY_CALL(legacy_send,0x601b)
LEGACY_CALL(legacy_recv,0x601c)
LEGACY_CALL(legacy_run,0x6065)
LEGACY_CALL(legacy_bell,0x6012)

int gh_hyp_error(uint64_t error){
	int32_t status=(int32_t)error;
	if(error!=(uint64_t)(int64_t)status&&error!=(uint32_t)status)return EPROTO;
	switch(status){
		case 0:return 0;
		case -1:return ENOTSUP;
		case -2:return EAGAIN;
		case 1:case 2:case 3:case 20:case 21:case 22:return EINVAL;
		case 10:return ENOMEM;
		case 30:case 50:case 51:case 52:case 53:return EACCES;
		case 31:case 32:case 54:return EBUSY;
		case 40:case 41:return EIO;
		default:return EPROTO;
	}
}

static bool gunyah_uid(const arm_smccc_res*uid){
	return (uint32_t)uid->a0==0xcd8fd5c1U&&(uint32_t)uid->a1==0xdb5f53a4U&&
		(uint32_t)uid->a2==0x36ce6592U&&(uint32_t)uid->a3==0x145f3d67U;
}

int gh_identify(gh_ident*ident){
	if(!ident)return EINVAL;
	int result=gh_hcall_smccc_ops.identify(ident);
	if(result!=ENODEV)return result;
	return gh_hcall_raw_ops.identify(ident);
}

int gh_abi_from_ident(const gh_ident*ident,gh_abi*abi){
	if(!ident||!abi||ident->entry==GH_ENTRY_NONE)return EINVAL;
	const gh_hcall_ops*ops;
	virt_engine_kind kind;
	if(ident->entry==GH_ENTRY_SMCCC){
		ops=&gh_hcall_smccc_ops;
		kind=VIRT_ENGINE_GUNYAH_UPSTREAM;
	}else if(ident->entry==GH_ENTRY_RAW){
		ops=&gh_hcall_raw_ops;
		kind=VIRT_ENGINE_GUNYAH_DOWNSTREAM;
	}else return ENOTSUP;
	uint64_t mask=GH_ABI_MSGQ|GH_ABI_SHARE|GH_ABI_LEND;
	if(ident->features[0]&BIT(5))mask|=GH_ABI_PROXY;
	if(ident->features[0]&BIT(1))mask|=GH_ABI_BELL;
	*abi=(gh_abi){.kind=kind,.hc=ops,.ops_mask=mask};
	return 0;
}

int gh_hyp_decode(gh_hyp*hyp,uint64_t api,const uint64_t features[3],bool legacy){
	if(!hyp||!features)return EINVAL;
	*hyp=(gh_hyp){.api=api,.features={features[0],features[1],features[2]},.legacy=legacy};
	if((api&0x3fff)!=1||!(api&BIT(15))||(api&BIT(14)))return ENOTSUP;
	return features[0]&GH_HYP_FEATURE_MSGQ?0:ENOTSUP;
}

int gh_hyp_identify(gh_hyp*hyp,bool legacy){
	if(!hyp)return EINVAL;
	if(!legacy){
		gh_ident ident={0};
		int result=gh_identify(&ident);
		if(result)return result;
		*hyp=(gh_hyp){.api=ident.api,.features={ident.features[0],ident.features[1],ident.features[2]},
			.legacy=ident.entry==GH_ENTRY_RAW,.ident=ident,
			.ops=ident.entry==GH_ENTRY_RAW?&gh_hcall_raw_ops:&gh_hcall_smccc_ops};
		return 0;
	}
	arm_smccc_res uid={0};
	arm_call_method method=arm_smccc_1_1_get_conduit();
	if(legacy){
		// only a platform that answers SMC has a downstream call to make
		if(method!=arm_call_method_smc)return ENODEV;
		arm_smccc_smc(0x86003f01U,0,0,0,0,0,0,0,&uid);
		bool first=uid.a0==0x19bd54bdU&&uid.a1==0x0b37571bU&&uid.a2==0x946f609bU&&uid.a3==0x54539de6U;
		bool second=uid.a0==0xbd54bd19U&&uid.a1==0x1b57370bU&&uid.a2==0x9b606f94U&&uid.a3==0xe69d5354U;
		if(!first&&!second)return ENODEV;
	}else{
		if(method==arm_call_method_smc)arm_smccc_smc(0x8600ff01U,0,0,0,0,0,0,0,&uid);
		if(method!=arm_call_method_smc||!gunyah_uid(&uid))arm_smccc_hvc(0x8600ff01U,0,0,0,0,0,0,0,&uid);
		if(!gunyah_uid(&uid))return ENODEV;
	}
	arm_smccc_1_2_regs args={.a0=legacy?0:GH_CALL(0x8000)},res={0};
	if(legacy)legacy_identify(&args,&res);
	else arm_smccc_1_2_hvc(&args,&res);
	const uint64_t features[]={res.a1,res.a2,res.a3};
	int result=gh_hyp_decode(hyp,res.a0,features,legacy);
	if(!result){
		hyp->ident=(gh_ident){.api=hyp->api,.features={hyp->features[0],hyp->features[1],hyp->features[2]},
			.entry=GH_ENTRY_RAW};
		hyp->ops=&gh_hcall_raw_ops;
	}
	return result;
}

int gh_hyp_send(const gh_hyp*hyp,uint64_t cap,const void*packet,size_t length,bool push,gh_hyp_status*status){
	if(hyp&&hyp->ops)return hyp->ops->send(&hyp->ident,cap,packet,length,push,status);
	if(status)*status=(gh_hyp_status){0};
	if(!hyp||!packet||!length||length>GH_RM_PACKET_SIZE||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={0},res={0};
	if(hyp->legacy){
		args=(arm_smccc_1_2_regs){.a0=cap,.a1=length,.a2=(uintptr_t)packet,.a3=push?1:0};
		legacy_send(&args,&res);
	}else{
		args=(arm_smccc_1_2_regs){.a0=GH_CALL(0x801b),.a1=cap,.a2=length,.a3=(uintptr_t)packet,.a4=push?1:0};
		arm_smccc_1_2_hvc(&args,&res);
	}
	if(status)*status=(gh_hyp_status){.raw=res.a0,.valid=true,
		.queue_ready=res.a0==0&&!!res.a1};
	return res.a0==61?EAGAIN:gh_hyp_error(res.a0);
}

int gh_hyp_recv(const gh_hyp*hyp,uint64_t cap,void*packet,size_t*length,gh_hyp_status*status){
	if(hyp&&hyp->ops)return hyp->ops->recv(&hyp->ident,cap,packet,length,status);
	if(status)*status=(gh_hyp_status){0};
	if(!hyp||!packet||!length||!*length||*length>GH_RM_PACKET_SIZE||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={0},res={0};
	if(hyp->legacy){
		args=(arm_smccc_1_2_regs){.a0=cap,.a1=(uintptr_t)packet,.a2=*length};
		legacy_recv(&args,&res);
	}else{
		args=(arm_smccc_1_2_regs){.a0=GH_CALL(0x801c),.a1=cap,.a2=(uintptr_t)packet,.a3=*length};
		arm_smccc_1_2_hvc(&args,&res);
	}
	if(status)*status=(gh_hyp_status){.raw=res.a0,.valid=true,
		.queue_ready=res.a0==0&&!!res.a2};
	if(res.a0==60)return EAGAIN;
	int result=gh_hyp_error(res.a0);
	if(result)return result;
	if(res.a1>*length)return EPROTO;
	*length=res.a1;
	return 0;
}

int gh_hyp_run(const gh_hyp*hyp,uint64_t cap,const uint64_t resume[3],gh_run_reply*reply){
	if(hyp&&hyp->ops)return hyp->ops->run(&hyp->ident,cap,resume,reply);
	if(!hyp||!resume||!reply||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={0},res={0};
	if(hyp->legacy){
		args=(arm_smccc_1_2_regs){.a0=cap,.a1=resume[0],.a2=resume[1],.a3=resume[2]};
		legacy_run(&args,&res);
	}else{
		args=(arm_smccc_1_2_regs){.a0=GH_CALL(0x8065),.a1=cap,.a2=resume[0],.a3=resume[1],.a4=resume[2]};
		arm_smccc_1_2_hvc(&args,&res);
	}
	int result=gh_hyp_error(res.a0);
	if(!result)*reply=(gh_run_reply){.state=res.a1,.data={hyp->legacy?res.a3:res.a2,hyp->legacy?res.a4:res.a3,hyp->legacy?res.a5:res.a4}};
	if(result)log_error("gunyah RUN cap=0x%llx raw=0x%llx state=0x%llx result=%d",
		(unsigned long long)cap,(unsigned long long)res.a0,(unsigned long long)res.a1,result);
	else if(res.a1==0x100)log_debug("gunyah RUN cap=0x%llx raw=0x%llx state=0x%llx result=0",
		(unsigned long long)cap,(unsigned long long)res.a0,(unsigned long long)res.a1);
	return result;
}

int gh_hyp_bell(const gh_hyp*hyp,uint64_t cap,uint64_t flags){
	if(hyp&&hyp->ops)return hyp->ops->bell(&hyp->ident,cap,flags);
	if(!hyp||!flags||cap==UINT64_MAX)return EINVAL;
	arm_smccc_1_2_regs args={0},res={0};
	if(hyp->legacy){
		args=(arm_smccc_1_2_regs){.a0=cap,.a1=flags};
		legacy_bell(&args,&res);
	}else{
		args=(arm_smccc_1_2_regs){.a0=GH_CALL(0x8012),.a1=cap,.a2=flags};
		arm_smccc_1_2_hvc(&args,&res);
	}
	int result=gh_hyp_error(res.a0);
	if(result)log_error("gunyah BELL cap=0x%llx flags=0x%llx raw=0x%llx result=%d",
		(unsigned long long)cap,(unsigned long long)flags,(unsigned long long)res.a0,result);
	return result;
}

int gh_hyp_unmap(const gh_hyp*hyp,uint64_t space,uint64_t extent,uint64_t address,uint32_t flags,uint64_t physical,size_t size){
	if(!hyp||hyp->legacy)return ENOTSUP;
	arm_smccc_1_2_regs args={.a0=GH_CALL(0x802c),.a1=space,.a2=extent,.a3=address,.a4=flags,.a5=physical,.a6=size},res={0};
	arm_smccc_1_2_hvc(&args,&res);
	int result=gh_hyp_error(res.a0);
	if(result)log_error("gunyah UNMAP space=0x%llx extent=0x%llx flags=0x%x raw=0x%llx",
		(unsigned long long)space,(unsigned long long)extent,flags,(unsigned long long)res.a0);
	return result;
}

int gh_hyp_donate(const gh_hyp*hyp,uint32_t flags,uint64_t from,uint64_t to,uint64_t physical,size_t size){
	if(!hyp||hyp->legacy)return ENOTSUP;
	arm_smccc_1_2_regs args={.a0=GH_CALL(0x8061),.a1=flags,.a2=from,.a3=to,.a4=physical,.a5=size},res={0};
	arm_smccc_1_2_hvc(&args,&res);
	int result=gh_hyp_error(res.a0);
	if(result)log_error("gunyah DONATE from=0x%llx to=0x%llx flags=0x%x raw=0x%llx",
		(unsigned long long)from,(unsigned long long)to,flags,(unsigned long long)res.a0);
	return result;
}
