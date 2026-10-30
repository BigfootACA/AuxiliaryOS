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
	f->uc.uc_mcontext.regs[0]=ctx->riscv.pc;
	f->uc.uc_mcontext.regs[2]=ctx->riscv.sp;
	memcpy(f->uc.uc_mcontext.fp.d.f,ctx->riscv.fregs,sizeof(ctx->riscv.fregs));
	f->uc.uc_mcontext.fp.d.fcsr=ctx->riscv.fcsr;
	f->uc.uc_sigmask=mask;
}

void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx){
	memcpy(ctx->riscv.gregs,f->uc.uc_mcontext.regs,sizeof(ctx->riscv.gregs));
	ctx->riscv.pc=f->uc.uc_mcontext.regs[0];
	ctx->riscv.sp=f->uc.uc_mcontext.regs[2];
	ctx->riscv.gregs[0]=0;
	ctx->riscv.sstatus&=~((uintn_t)(1U<<8)|(1U<<18)|(1U<<19)|2U);
	memcpy(ctx->riscv.fregs,f->uc.uc_mcontext.fp.d.f,sizeof(ctx->riscv.fregs));
	ctx->riscv.fcsr=f->uc.uc_mcontext.fp.d.fcsr&0xff;
}

bool signal_frame_valid(const struct rt_sigframe*f,uintn_t address){
	uintn_t pc=f->uc.uc_mcontext.regs[0],sp=f->uc.uc_mcontext.regs[2];
	if(address<VIRT_USER_START||address>VIRT_USER_END-sizeof(*f))return false;
	if(pc<VIRT_USER_START||pc>=VIRT_USER_END||(pc&1))return false;
	if(sp<VIRT_USER_START||sp>=VIRT_USER_END)return false;
	for(unsigned i=0;i<3;i++)if(f->uc.uc_mcontext.fp.q.reserved[i])return false;
	return true;
}

static_assert(offsetof(struct k_ucontext,uc_stack)==2*sizeof(uintn_t),"RISC-V ucontext stack ABI");
static_assert(offsetof(struct k_ucontext,uc_sigmask)==5*sizeof(uintn_t),"RISC-V signal mask ABI");
static_assert(offsetof(struct k_ucontext,uc_mcontext)==(WORD_SIZE==8?176:160),"RISC-V mcontext ABI");
static_assert(sizeof(((struct sigcontext*)0)->fp)==528,"RISC-V FP signal ABI");

void signal_context_enter(cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret){
	ctx->riscv.gregs[10]=sig;
	ctx->riscv.gregs[11]=frame_addr;
	ctx->riscv.gregs[12]=frame_addr+offsetof(struct rt_sigframe,uc);
	ctx->riscv.gregs[1]=ret;
	ctx->riscv.pc=handler;
	ctx->riscv.sp=frame_addr;
}

intn_t signal_context_return_value(cpu_context*ctx){return ctx->riscv.gregs[10];}
