/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Run the production ARM32 syscall entry with stubbed dispatch targets. */
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>

struct arm_frame{
	uint32_t r[13];
	uint32_t sp,lr,pc,cpsr,far,fsr,vector;
};

struct context{
	uint64_t arch,size;
	union{
		uint8_t pad[2048-16];
		struct arm_frame arm;
	};
};

_Static_assert(sizeof(struct arm_frame)==0x50,"ARM frame size mismatch");
_Static_assert(sizeof(struct context)==2048,"context size mismatch");
_Static_assert(offsetof(struct context,arm)==16,"ARM frame offset mismatch");

extern int syscall_handle(void*context);

static unsigned passed,failed;
static bool internal_call;
static uint32_t dispatched,dispatched_args[6];

void*task_current(void){return NULL;}
bool exec_task_owns_syscall(const void*owner,const void*context){
	(void)owner;(void)context;
	return false;
}
int exec_task_fast_trap(void*owner,void*context){
	(void)owner;(void)context;
	return 0;
}
bool exec_task_syscall(void*owner,void*context){
	(void)owner;(void)context;
	return false;
}
bool seccomp_reject(void*task,void*context,bool binding){
	(void)task;(void)context;(void)binding;
	return false;
}
void security_audit_flush(void){}

int32_t syscall_dispatch(uint32_t nr,uint32_t a0,uint32_t a1,uint32_t a2,
	uint32_t a3,uint32_t a4,uint32_t a5){
	uint32_t args[]={a0,a1,a2,a3,a4,a5};
	internal_call=false,dispatched=nr;
	memcpy(dispatched_args,args,sizeof(args));
	return 0;
}

int32_t syscall_dispatch_internal(uint32_t nr,uint32_t a0,uint32_t a1,
	uint32_t a2,uint32_t a3,uint32_t a4,uint32_t a5){
	uint32_t args[]={a0,a1,a2,a3,a4,a5};
	internal_call=true,dispatched=nr;
	memcpy(dispatched_args,args,sizeof(args));
	return 0;
}

static void check_call(uint32_t nr,bool internal,uint32_t target,
	const uint32_t input[6],const uint32_t expected[6]){
	struct context context={.arch=3,.size=sizeof(context)};
	context.arm.r[7]=nr,context.arm.vector=2;
	memcpy(context.arm.r,input,sizeof(uint32_t)*6);
	internal_call=false,dispatched=UINT32_MAX;
	memset(dispatched_args,0,sizeof(dispatched_args));
	if(!syscall_handle(&context)){
		printf("FAIL entry %u: not recognised as a syscall\n",nr);
		failed++;
		return;
	}
	if(internal_call!=internal||dispatched!=target){
		printf("FAIL entry %u: %s dispatch %u, expected %s %u\n",nr,
			internal_call?"internal":"native",dispatched,
			internal?"internal":"native",target);
		failed++;
		return;
	}
	if(memcmp(dispatched_args,expected,sizeof(dispatched_args))){
		printf("FAIL entry %u: arguments were not translated\n",nr);
		failed++;
		return;
	}
	passed++;
}

int main(void){
	const uint32_t args[]={11,22,33,44,55,66};
	const uint32_t scalar_args[]={11,22,33,0x10203040,0x50607080,0x90a0b0c0};
	const uint32_t offset_args[]={11,22,33,0x10203040,0x50607080,0x90a0b0c0};
	const uint32_t offset_expected[]={11,22,33,0,0x10203040,0x50607080};
	check_call(327,true,65600,args,args);
	check_call(3,false,3,args,args);
	check_call(180,false,180,scalar_args,scalar_args);
	check_call(181,false,181,scalar_args,scalar_args);
	check_call(361,false,69,offset_args,offset_expected);
	check_call(362,false,70,offset_args,offset_expected);
	printf("ARM entry ABI: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
