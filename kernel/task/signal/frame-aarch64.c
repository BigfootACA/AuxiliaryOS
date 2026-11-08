#include"frame-aarch64.h"

const uint32_t signal_sigtramp[2]={0xD2801168,0xD4000001};

/*
 * A pstate coming back from user memory cannot be trusted. Linux checks that
 * the mode is EL0t and that DAIF is clear and refuses the frame otherwise;
 * forcing those bits here is the same guarantee, and means a corrupted frame
 * kills the process rather than returning it into EL1 with interrupts off.
 */
#define PSR_MODE_MASK 0x0000001FULL
#define PSR_DAIF_MASK 0x000003C0ULL
#define PSR_IL        (1ULL<<20)
#define PSR_SS        (1ULL<<21)
#define PSR_USER_BITS 0xF0001C00ULL
#define PSR_USER_BITS_HIGH 0x03000000ULL

static bool sanitise_pstate_valid(uint64_t pstate){
	return !(pstate&PSR_MODE_MASK)&&!(pstate&(PSR_DAIF_MASK|PSR_IL|PSR_SS));
}

static uint64_t sanitise_pstate(uint64_t pstate){
	/* Keep only the EL0 condition flags and controls Linux permits. */
	if(!sanitise_pstate_valid(pstate))return 0;
	return pstate&(PSR_USER_BITS|PSR_USER_BITS_HIGH);
}

void signal_frame_save(struct rt_sigframe*f,cpu_context*ctx,uint64_t mask){
	int i;
	struct fpsimd_context*fp;
	struct sve_context*sve;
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
	sve=(struct sve_context*)(f->uc.uc_mcontext.__reserved+sizeof(*fp));
	if(arch_task_sve_active(task_current())){
		sve->head.magic=SVE_MAGIC,sve->head.size=sizeof(*sve),sve->vl=SVE_VL,sve->flags=0,sve->reserved=0;
		memcpy(sve->zregs,cpu->vregs,sizeof(sve->zregs));
		arch_task_sve_copy_out(task_current(),sve->predicates,sve->ffr);
		end=(struct aarch64_ctx*)(sve+1);
	}else end=(struct aarch64_ctx*)sve;
	// a zero header ends the record list
	end->magic=0,end->size=0;
}

static noreturn void bad_frame(struct rt_sigframe*f){
	free(f);
	signal_terminate(SIGSEGV);
}

void signal_frame_restore(struct rt_sigframe*f,cpu_context*ctx){
	int i;
	const struct fpsimd_context*fp;
	const struct sve_context*sve;
	const uint8_t*records=f->uc.uc_mcontext.__reserved;
	size_t offset=0;
	cpu_context_aarch64*cpu=&ctx->arm64;
	if(!sanitise_pstate_valid(f->uc.uc_mcontext.pstate))bad_frame(f);
	for(i=0;i<31;i++)cpu->gregs[i]=f->uc.uc_mcontext.regs[i];
	cpu->sp=f->uc.uc_mcontext.sp;
	cpu->elr=f->uc.uc_mcontext.pc;
	cpu->spsr=sanitise_pstate(f->uc.uc_mcontext.pstate);
	fp=NULL,sve=NULL;
	while(offset+sizeof(struct aarch64_ctx)<=sizeof(f->uc.uc_mcontext.__reserved)){
		const struct aarch64_ctx*head=(const struct aarch64_ctx*)(records+offset);
		if(!head->magic&&!head->size)break;
		if(!head->magic||head->size<16||head->size%16||
			head->size>sizeof(f->uc.uc_mcontext.__reserved)-offset)bad_frame(f);
		if(head->magic==FPSIMD_MAGIC){
			if(fp||head->size!=sizeof(*fp))bad_frame(f);
			fp=(const struct fpsimd_context*)head;
		}else if(head->magic==SVE_MAGIC){
			if(sve||(head->size!=16&&head->size!=sizeof(*sve)))bad_frame(f);
			sve=(const struct sve_context*)head;
			if(sve->vl!=SVE_VL||sve->flags||sve->reserved)bad_frame(f);
		}
		offset+=head->size;
	}
	if(!fp||offset+sizeof(struct aarch64_ctx)>sizeof(f->uc.uc_mcontext.__reserved))
		bad_frame(f);
	if(fp){
		cpu->fpsr=fp->fpsr;
		cpu->fpcr=fp->fpcr;
		memcpy(cpu->vregs,fp->vregs,sizeof(fp->vregs));
	}
	if(sve&&sve->head.size==sizeof(*sve)){
		memcpy(cpu->vregs,sve->zregs,sizeof(sve->zregs));
		arch_task_sve_copy_in(task_current(),sve->predicates,sve->ffr);
	}
	else arch_task_sve_disable(task_current());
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
	arch_task_sve_disable(task_current());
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
