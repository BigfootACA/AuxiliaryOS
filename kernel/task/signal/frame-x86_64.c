/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"frame-x86_64.h"
/* mov $139,%eax; syscall; ud2 -- the kernel's asm-generic syscall numbers. */
const uint8_t signal_sigtramp[9]={0xb8,139,0,0,0,0x0f,0x05,0x0f,0x0b};

#define GPRS(OP) \
	OP(r8) OP(r9) OP(r10) OP(r11) OP(r12) OP(r13) OP(r14) OP(r15) \
	OP(rdi) OP(rsi) OP(rbp) OP(rbx) OP(rdx) OP(rax) OP(rcx) OP(rsp) OP(rip)

void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask){
	struct sigcontext*m=&f->uc.uc_mcontext;
	cpu_context_x86_64*r=&ctx->x86_64;
	#define SAVE(name) m->name=r->name;
	GPRS(SAVE)
	#undef SAVE
	m->rflags=r->rflags,m->cs=0x23,m->ss=0x1b;
	m->error=r->error,m->vector=r->vector,m->cr2=r->cr2,m->oldmask=mask;
	f->uc.uc_flags=6,f->uc.uc_sigmask=mask;
	memcpy(f->fpstate,r->fx,sizeof(f->fpstate));
}

void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx){
	struct sigcontext*m=&f->uc.uc_mcontext;
	cpu_context_x86_64*r=&ctx->x86_64;
	#define RESTORE(name) r->name=m->name;
	GPRS(RESTORE)
	#undef RESTORE
	r->rflags=(m->rflags&0xcd5)|0x202;
	r->cs=0x23,r->ss=0x1b;
	memcpy(r->fx,f->fpstate,sizeof(r->fx));
	*(uint32_t*)&r->fx[24]&=0xffbf;
}

static bool user_pointer(uint64_t address){return address>=VIRT_USER_START&&address<VIRT_USER_END;}

bool signal_frame_valid(const struct rt_sigframe*f,uintn_t address){
	const struct sigcontext*m=&f->uc.uc_mcontext;
	if(address<VIRT_USER_START||address>VIRT_USER_END-sizeof(*f)||(address&15)!=8)return false;
	if(m->fpstate!=address+offsetof(struct rt_sigframe,fpstate))return false;
	if(!user_pointer(m->rip)||!user_pointer(m->rsp)||m->cs!=0x23||m->ss!=0x1b)return false;
	if(f->uc.uc_link&&!user_pointer(f->uc.uc_link))return false;
	if(f->pretcode&&!user_pointer(f->pretcode))return false;
	if(f->uc.uc_stack.flags&~2||(!f->uc.uc_stack.sp&&f->uc.uc_stack.size))return false;
	if(f->uc.uc_stack.sp&&(!user_pointer(f->uc.uc_stack.sp)||
		f->uc.uc_stack.size>VIRT_USER_END-f->uc.uc_stack.sp))return false;
	return true;
}

bool signal_context_supported(cpu_context*ctx){return ctx->arch==ARCH_X86_64;}
uintn_t signal_context_sp(cpu_context*ctx){return ctx->x86_64.rsp;}
intn_t signal_context_return_value(cpu_context*ctx){return ctx->x86_64.rax;}

void signal_context_enter(cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret){
	(void)ret;
	ctx->x86_64.rsp=frame_addr;
	ctx->x86_64.rip=handler;
	ctx->x86_64.rdi=sig;
	ctx->x86_64.rsi=frame_addr+offsetof(struct rt_sigframe,info);
	ctx->x86_64.rdx=frame_addr+offsetof(struct rt_sigframe,uc);
}
