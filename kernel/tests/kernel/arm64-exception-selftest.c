/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<reference/esr.h>
#include<asm.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/task/signal.h>
#include<kernel/task/context.h>
#include<kernel/tests/selftest.h>
#include<context.h>
#include<exception.h>

#if defined(__aarch64__)&&CONFIG_FULL_SELFTEST
extern void arm64_user_fault_signal_test(const cpu_context_aarch64*,int*,int*,uint64_t*);
extern bool arm64_user_fault_dispatch_test(exception_type,cpu_context*);
extern bool arm64_user_wfx_test(exception_type,cpu_context*);
extern bool arm64_user_ctr_test(exception_type,cpu_context*);

static bool check(bool good,const char*message){
	if(!good)log_error("FAIL: %s",message);
	return good;
}

static bool expect(const cpu_context_aarch64*cpu,int sig,int code,uint64_t address,
	const char*message){
	int got_sig,got_code;
	uint64_t got_address;
	arm64_user_fault_signal_test(cpu,&got_sig,&got_code,&got_address);
	return check(got_sig==sig&&got_code==code&&got_address==address,message);
}

static int arm64_exception_selftest(void){
	cpu_context_aarch64 cpu={0};
	unsigned passed=0,failed=0;
	cpu.elr=UINT64_C(0x12340000);
	cpu.sp=UINT64_C(0x56780000);
	cpu.far=UINT64_C(0x9abc0000);
	cpu.esr_data.EC=ESR_EC_UNKNOWN;
	(expect(&cpu,SIGILL,ILL_ILLOPC,cpu.elr,"undefined instruction reports ELR")?passed++:failed++);
	cpu.esr_data.EC=ESR_EC_SP_ALIGN;
	(expect(&cpu,SIGBUS,BUS_ADRALN,cpu.sp,"SP alignment reports SP")?passed++:failed++);
	cpu.esr_data.EC=ESR_EC_PC_ALIGN;
	(expect(&cpu,SIGBUS,BUS_ADRALN,cpu.far,"PC alignment reports FAR")?passed++:failed++);
	cpu.esr_data.EC=ESR_EC_LOW_EL_DATA_ABRT;
	cpu.esr_data.ISS.data_abrt.FnV=false;
	(expect(&cpu,SIGSEGV,SEGV_MAPERR,cpu.far,"valid data FAR is reported")?passed++:failed++);
	cpu.esr_data.ISS.data_abrt.WnR=true;
	cpu.esr_data.ISS.data_abrt.DFSC=ESR_ISS_FSC_PERMISSION_L3;
	(expect(&cpu,SIGSEGV,SEGV_MAPERR,cpu.far,"permission fault without a VMA is MAPERR")?passed++:failed++);
	cpu.esr_data.ISS.data_abrt.DFSC=ESR_ISS_FSC_ACCESS_FLAG_L3;
	(expect(&cpu,SIGSEGV,SEGV_MAPERR,cpu.far,"access flag fault without a VMA is MAPERR")?passed++:failed++);
	cpu.esr_data.ISS.data_abrt.FnV=true;
	(expect(&cpu,SIGSEGV,SEGV_MAPERR,0,"invalid data FAR is cleared")?passed++:failed++);
	cpu.esr_data.EC=ESR_EC_LOW_EL_INS_ABRT;
	cpu.esr_data.ISS.ins_abrt.FnV=false;
	(expect(&cpu,SIGSEGV,SEGV_MAPERR,cpu.far,"valid instruction FAR is reported")?passed++:failed++);
	cpu.esr_data.ISS.ins_abrt.IFSC=ESR_ISS_FSC_PERMISSION_L3;
	(expect(&cpu,SIGSEGV,SEGV_MAPERR,cpu.far,"instruction permission fault without a VMA is MAPERR")?passed++:failed++);
	cpu.esr_data.ISS.ins_abrt.FnV=true;
	(expect(&cpu,SIGSEGV,SEGV_MAPERR,0,"invalid instruction FAR is cleared")?passed++:failed++);
	cpu.esr_data.EC=ESR_EC_TRAP_FPE_AARCH64;
	cpu.esr_data.ISS.trap_fpe.TFV=false;
	(expect(&cpu,SIGFPE,FPE_FLTUNK,cpu.elr,"unknown FP cause reports ELR")?passed++:failed++);
	cpu.esr_data.ISS.trap_fpe.TFV=true;
	cpu.esr_data.ISS.trap_fpe.IOF=true;
	(expect(&cpu,SIGFPE,FPE_FLTINV,cpu.elr,"invalid FP operation maps to FLTINV")?passed++:failed++);
	cpu.esr_data.ISS.trap_fpe.IOF=false;
	cpu.esr_data.ISS.trap_fpe.DZF=true;
	(expect(&cpu,SIGFPE,FPE_FLTDIV,cpu.elr,"FP divide maps to FLTDIV")?passed++:failed++);
	cpu.esr_data.ISS.trap_fpe.DZF=false;
	cpu.esr_data.ISS.trap_fpe.OFF=true;
	(expect(&cpu,SIGFPE,FPE_FLTOVF,cpu.elr,"FP overflow maps to FLTOVF")?passed++:failed++);
	cpu.esr_data.ISS.trap_fpe.OFF=false;
	cpu.esr_data.ISS.trap_fpe.UFF=true;
	(expect(&cpu,SIGFPE,FPE_FLTUND,cpu.elr,"FP underflow maps to FLTUND")?passed++:failed++);
	cpu.esr_data.ISS.trap_fpe.UFF=false;
	cpu.esr_data.ISS.trap_fpe.TXF=true;
	(expect(&cpu,SIGFPE,FPE_FLTRES,cpu.elr,"FP inexact maps to FLTRES")?passed++:failed++);
	cpu.esr_data.EC=ESR_EC_TRAP_WFX;
	cpu.esr_data.ISS.wfx.TI=ESR_ISS_WFE_TI;
	(expect(&cpu,SIGILL,ILL_ILLOPC,cpu.elr,"unhandled WFE reports ELR")?passed++:failed++);
	cpu.esr_data.EC=(esr_ec)0x2f;
	(expect(&cpu,SIGILL,ILL_ILLOPC,cpu.elr,"unknown user trap reports ELR")?passed++:failed++);
	cpu.esr_data.EC=ESR_EC_TRAP_WFX;
	cpu.esr_data.ISS.wfx.TI=ESR_ISS_WFI_TI;
	static cpu_context wfi;
	wfi.arch=ARCH_ARM64;
	wfi.size=CPU_CONTEXT_FRAME_SIZE;
	wfi.arm64=cpu;
	(check(arm64_user_wfx_test(EXC_TYPE_SYNC|EXC_EL_LOW,&wfi)&&
		wfi.arm64.elr==cpu.elr+4,"trapped WFI skips the instruction")?passed++:failed++);
	/* MRS Xt, CTR_EL0 is op0 3, op1 3, CRn 0, CRm 0, op2 1. */
	const esr_iss_msr_mrs_data ctr={.Direction=ESR_ISS_DIR_READ,.Rt=7,.Op1=3,.Op2=1,.Op0=3};
	static cpu_context mrs;
	mrs.arch=ARCH_ARM64;
	mrs.size=CPU_CONTEXT_FRAME_SIZE;
	mrs.arm64=cpu;
	/* The ISS of one kind covers the whole syndrome: the class goes in after it. */
	mrs.arm64.esr_data.ISS.msr_mrs=ctr;
	mrs.arm64.esr_data.EC=ESR_EC_TRAP_SYS_REG_INS;
	(check(arm64_user_ctr_test(EXC_TYPE_SYNC|EXC_EL_LOW,&mrs)&&mrs.arm64.elr==cpu.elr+4&&
		mrs.arm64.x7==arm_cache_type_user()&&(mrs.arm64.x7&BIT(31)),"a trapped read of CTR_EL0 gets the value of the system")?passed++:failed++);
	mrs.arm64.esr_data.ISS.msr_mrs.Rt=31;
	(check(arm64_user_ctr_test(EXC_TYPE_SYNC|EXC_EL_LOW,&mrs)&&mrs.arm64.elr==cpu.elr+8&&
		mrs.arm64.sp==cpu.sp,"and one into XZR writes no register")?passed++:failed++);
	mrs.arm64.esr_data.ISS.msr_mrs.Op2=7;
	(check(!arm64_user_ctr_test(EXC_TYPE_SYNC|EXC_EL_LOW,&mrs),"DCZID_EL0 is not taken for CTR_EL0")?passed++:failed++);
	mrs.arm64.esr_data.ISS.msr_mrs.Op2=1;
	mrs.arm64.esr_data.ISS.msr_mrs.Direction=ESR_ISS_DIR_WRITE;
	(check(!arm64_user_ctr_test(EXC_TYPE_SYNC|EXC_EL_LOW,&mrs)&&mrs.arm64.elr==cpu.elr+8,
		"a write to CTR_EL0 stays undefined")?passed++:failed++);
	mrs.arm64.esr_data.ISS.msr_mrs.Direction=ESR_ISS_DIR_READ;
	(check(!arm64_user_ctr_test(EXC_TYPE_SYNC|EXC_EL_CUR,&mrs),"nor is a trap of the kernel taken")?passed++:failed++);
	cpu_context context={.arch=ARCH_ARM64,.size=CPU_CONTEXT_FRAME_SIZE,.arm64=cpu};
	(check(!arm64_user_fault_dispatch_test(EXC_TYPE_SYNC|EXC_EL_CUR,&context),
		"a current-EL fault never enters the user signal path")?passed++:failed++);
	log_info("ARM64 user fault signal self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_exception,"arm64-exception-signal",
	"Linux signal address and floating-point codes",arm64_exception_selftest,0);
#endif
