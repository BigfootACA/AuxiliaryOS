#include"frame-riscv.h"

const unsigned char signal_sigtramp[]={
	0x93,0x08,0xb0,0x08,
	0x73,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00
};

bool signal_context_supported(cpu_context*ctx){
	return ctx&&(ctx->arch==ARCH_RISCV32||ctx->arch==ARCH_RISCV64);
}

uintn_t signal_context_sp(cpu_context*ctx){return ctx->riscv.sp;}

void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask){
	memcpy(f->uc.uc_mcontext.regs,ctx->riscv.gregs,sizeof(ctx->riscv.gregs));
	f->uc.uc_mcontext.sstatus=ctx->riscv.sstatus;
	f->uc.uc_mcontext.sepc=ctx->riscv.sepc;
	f->uc.uc_mcontext.scause=ctx->riscv.scause;
	f->uc.uc_mcontext.stval=ctx->riscv.stval;
	f->uc.uc_mcontext.pc=ctx->riscv.pc;
	f->uc.uc_mcontext.sp=ctx->riscv.sp;
	f->uc.uc_sigmask=mask;
}

void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx){
	memcpy(ctx->riscv.gregs,f->uc.uc_mcontext.regs,sizeof(ctx->riscv.gregs));
	ctx->riscv.sstatus=f->uc.uc_mcontext.sstatus;
	ctx->riscv.sepc=f->uc.uc_mcontext.sepc;
	ctx->riscv.scause=f->uc.uc_mcontext.scause;
	ctx->riscv.stval=f->uc.uc_mcontext.stval;
	ctx->riscv.pc=f->uc.uc_mcontext.pc;
	ctx->riscv.sp=f->uc.uc_mcontext.sp;
}

void signal_context_enter(cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret){
	ctx->riscv.gregs[10]=sig;
	ctx->riscv.gregs[11]=frame_addr;
	ctx->riscv.gregs[12]=frame_addr+offsetof(struct rt_sigframe,uc);
	ctx->riscv.gregs[1]=ret;
	ctx->riscv.pc=handler;
	ctx->riscv.sp=frame_addr;
}

intn_t signal_context_return_value(cpu_context*ctx){return ctx->riscv.gregs[10];}
