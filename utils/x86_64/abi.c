/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<setjmp.h>
#include<kernel/task/context.h>

extern intn_t syscall(intn_t number,...);
extern void arch_task_switch(cpu_context*from,cpu_context*to,uintn_t flags,void*cookie);
static cpu_context parent,child;
static uint8_t stack[16384] cdecl_attr(aligned(16));
static unsigned switches,stage;
static jmp_buf jump;

static void mxcsr_set(uint32_t value){asm volatile("ldmxcsr %0"::"m"(value));}
static uint32_t mxcsr_get(void){
	uint32_t value;
	asm volatile("stmxcsr %0":"=m"(value));
	return value;
}

void sched_post_switch(void*cookie){
	if(cookie!=(void*)0x1234)stage=100;
	switches++;
}

extern void abi_child_start(void);
noreturn void abi_child_entry(uintn_t entry_sp){
	register uint64_t marker asm("r13")=UINT64_C(0x123456789abcdef0);
	if((entry_sp&15)!=8)stage=103;
	if(mxcsr_get()!=0x1f80)stage=101;
	mxcsr_set(0x5f80);
	asm volatile("":"+r"(marker));
	arch_task_switch(&child,&parent,0x202,(void*)0x1234);
	asm volatile("":"+r"(marker));
	if(marker!=UINT64_C(0x123456789abcdef0)||mxcsr_get()!=0x5f80)stage=102;
	arch_task_switch(&child,&parent,0x202,(void*)0x1234);
	__builtin_trap();
}

int abi_main(void){
	int value;
	volatile unsigned jumped=0;
	register uint64_t marker asm("r12")=UINT64_C(0xfedcba9876543210);
	value=setjmp(jump);
	if(!value){jumped=1;longjmp(jump,0);}
	if(value!=1||jumped!=1)return 1;
	value=setjmp(jump);
	if(!value)longjmp(jump,73);
	if(value!=73)return 2;
	if(syscall(39,0L,0L,0L,0L,0L,0L)<=0)return 3;
	intn_t address=syscall(9,0L,4096L,3L,0x22L,-1L,0L);
	if(address<0)return 4;
	volatile uint8_t*memory=(void*)address;
	memory[0]=0x12,memory[4095]=0x34;
	if(memory[0]!=0x12||memory[4095]!=0x34)return 5;
	if(syscall(11,address,4096L,0L,0L,0L,0L))return 6;
	if(syscall(9,0L,4096L,3L,0x22L,-1L,1L)!=-22)return 7;
	child.x86_64.rsp=(uintn_t)(stack+sizeof(stack))-8;
	child.x86_64.rip=(uintn_t)abi_child_start;
	*(uint16_t*)&child.x86_64.fx[0]=0x37f;
	*(uint32_t*)&child.x86_64.fx[24]=0x1f80;
	mxcsr_set(0x3f80);
	asm volatile("":"+r"(marker));
	arch_task_switch(&parent,&child,0x202,(void*)0x1234);
	asm volatile("":"+r"(marker));
	if(marker!=UINT64_C(0xfedcba9876543210)||mxcsr_get()!=0x3f80)return 8;
	arch_task_switch(&parent,&child,0x202,(void*)0x1234);
	if(stage)return (int)stage;
	if(switches!=4||parent.x86_64.rflags!=0x202||child.x86_64.rflags!=0x202)return 9;
	return 0;
}
