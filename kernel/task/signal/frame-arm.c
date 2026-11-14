#include"frame-arm.h"

const uint32_t signal_sigtramp[2]={0xE3A0708B,0xEF000000};

#define ARM_CPSR_E BIT(9)
#define ARM_CPSR_J BIT(24)

static uint32_t sanitise_cpsr(uint32_t cpsr){
	/* User mode with asynchronous exceptions enabled; Jazelle/endian state off. */
	cpsr&=~(ARM_CPSR_MODE_MASK|ARM_CPSR_AIF_MASK|ARM_CPSR_E|ARM_CPSR_J);
	return cpsr|ARM_CPSR_MODE_USR;
}

void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask){
	int i;
	struct sigcontext*m=&f->uc.uc_mcontext;
	cpu_context_arm*cpu=&ctx->arm;
	f->uc.uc_sigmask=mask;
	m->trap_no=cpu->vector;
	m->error_code=cpu->fsr;
	m->oldmask=(uint32_t)mask;
	for(i=0;i<13;i++)m->regs[i]=cpu->gregs[i];
	m->arm_sp=cpu->sp;
	m->arm_lr=cpu->lr;
	m->arm_pc=cpu->pc;
	m->arm_cpsr=cpu->cpsr;
	m->fault_address=cpu->far;
	struct arm_vfp_sigframe*fp=(void*)f->uc.uc_regspace;
	fp->magic=0x56465001;
	fp->size=sizeof(*fp);
	memcpy(fp->regs,cpu->vfp,sizeof(fp->regs));
	fp->fpscr=cpu->fpscr;
	fp->fpexc=BIT(30);
}

void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx){
	int i;
	struct sigcontext*m=&f->uc.uc_mcontext;
	cpu_context_arm*cpu=&ctx->arm;
	const struct arm_vfp_sigframe*fp=(void*)f->uc.uc_regspace;
	if(fp->magic!=0x56465001||fp->size!=sizeof(*fp)){
		free(f);
		signal_terminate(SIGSEGV);
	}
	memcpy(cpu->vfp,fp->regs,sizeof(cpu->vfp));
	cpu->fpscr=fp->fpscr;
	for(i=0;i<13;i++)cpu->gregs[i]=m->regs[i];
	cpu->sp=m->arm_sp;
	cpu->lr=m->arm_lr;
	cpu->pc=m->arm_pc;
	cpu->cpsr=sanitise_cpsr(m->arm_cpsr);
}

bool signal_context_supported(cpu_context*ctx){
	return ctx->arch==ARCH_ARM;
}

uintn_t signal_context_sp(cpu_context*ctx){
	return (uintn_t)ctx->arm.sp;
}

void signal_context_enter(
	cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret
){
	uint32_t target=(uint32_t)handler;
	ctx->arm.sp=(uint32_t)frame_addr;
	ctx->arm.pc=target&~1U;
	ctx->arm.cpsr=sanitise_cpsr(ctx->arm.cpsr);
	if(target&1U)ctx->arm.cpsr|=ARM_CPSR_T;
	else ctx->arm.cpsr&=~ARM_CPSR_T;
	ctx->arm.r0=(uint32_t)sig;
	ctx->arm.r1=(uint32_t)(frame_addr+offsetof(struct rt_sigframe,info));
	ctx->arm.r2=(uint32_t)(frame_addr+offsetof(struct rt_sigframe,uc));
	ctx->arm.lr=(uint32_t)ret;
}

intn_t signal_context_return_value(cpu_context*ctx){
	return (intn_t)(uintn_t)ctx->arm.r0;
}
