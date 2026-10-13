#include"frame-aarch64.h"

const uint32_t signal_sigtramp[2]={0xD2801168,0xD4000001};

/*
 * A pstate coming back from user memory cannot be trusted. Linux checks that
 * the mode is EL0t and that DAIF is clear and refuses the frame otherwise;
 * forcing those bits here is the same guarantee, and means a corrupted frame
 * kills the process rather than returning it into EL1 with interrupts off.
 */
#define PSR_MODE_MASK 0x0000000FULL
#define PSR_DAIF_MASK 0x000003C0ULL

static uint64_t sanitise_pstate(uint64_t pstate){
	// EL0t, interrupts enabled, everything else the user's business
	pstate&=~(PSR_MODE_MASK|PSR_DAIF_MASK);
	return pstate;
}

void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask){
	int i;
	struct fpsimd_context*fp;
	struct aarch64_ctx*end;
	cpu_context_aarch64*cpu=&ctx->arm64;
	f->uc.uc_sigmask=mask;
	for(i=0;i<31;i++)f->uc.uc_mcontext.regs[i]=cpu->gregs[i];
	f->uc.uc_mcontext.sp=cpu->sp;
	f->uc.uc_mcontext.pc=cpu->elr;
	f->uc.uc_mcontext.pstate=cpu->spsr;
	f->uc.uc_mcontext.fault_address=cpu->far;
	/*
	 * The vector registers have to travel with the frame. A handler is
	 * ordinary compiled code and will use them, and without this the
	 * interrupted computation would come back with them clobbered.
	 */
	fp=(struct fpsimd_context*)f->uc.uc_mcontext.__reserved;
	fp->head.magic=FPSIMD_MAGIC;
	fp->head.size=sizeof(*fp);
	fp->fpsr=(uint32_t)cpu->fpsr;
	fp->fpcr=(uint32_t)cpu->fpcr;
	memcpy(fp->vregs,cpu->vregs,sizeof(fp->vregs));
	// a zero header ends the record list
	end=(struct aarch64_ctx*)(f->uc.uc_mcontext.__reserved+sizeof(*fp));
	end->magic=0,end->size=0;
}

void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx){
	int i;
	const struct fpsimd_context*fp;
	cpu_context_aarch64*cpu=&ctx->arm64;
	for(i=0;i<31;i++)cpu->gregs[i]=f->uc.uc_mcontext.regs[i];
	cpu->sp=f->uc.uc_mcontext.sp;
	cpu->elr=f->uc.uc_mcontext.pc;
	cpu->spsr=sanitise_pstate(f->uc.uc_mcontext.pstate);
	fp=(const struct fpsimd_context*)f->uc.uc_mcontext.__reserved;
	if(fp->head.magic==FPSIMD_MAGIC&&fp->head.size==sizeof(*fp)){
		cpu->fpsr=fp->fpsr;
		cpu->fpcr=fp->fpcr;
		memcpy(cpu->vregs,fp->vregs,sizeof(fp->vregs));
	}
}

bool signal_context_supported(cpu_context*ctx){
	return ctx->arch==ARCH_ARM64;
}

uintn_t signal_context_sp(cpu_context*ctx){
	return (uintn_t)ctx->arm64.sp;
}

void signal_context_enter(
	cpu_context*ctx,uintn_t frame_addr,int sig,uint64_t handler,uintn_t ret
){
	ctx->arm64.sp=frame_addr;
	ctx->arm64.elr=handler;
	ctx->arm64.spsr=sanitise_pstate(ctx->arm64.spsr);
	ctx->arm64.x0=(uint64_t)sig;
	ctx->arm64.x1=frame_addr+offsetof(struct rt_sigframe,info);
	ctx->arm64.x2=frame_addr+offsetof(struct rt_sigframe,uc);
	ctx->arm64.lr=ret;
}

intn_t signal_context_return_value(cpu_context*ctx){
	return (intn_t)ctx->arm64.x0;
}
