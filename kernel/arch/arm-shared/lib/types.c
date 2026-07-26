#include<assert.h>
#include<defines.h>
#include<string.h>
#include<stdbool.h>
#include<call.h>
#include<reference/esr.h>

const char*arm_call_method_to_string(arm_call_method method,const char*def){
	switch(method){
		case arm_call_method_svc:return "Supervisor Call";
		case arm_call_method_hvc:return "Hypervisor Call";
		case arm_call_method_smc:return "Secure Monitor Call";
		default:return def;
	}
}

const char*arm_call_method_to_short_string(arm_call_method method,const char*def){
	switch(method){
		case arm_call_method_svc:return "svc";
		case arm_call_method_hvc:return "hvc";
		case arm_call_method_smc:return "smc";
		default:return def;
	}
}

bool arm_short_string_to_call_method(arm_call_method*method,const char*val){
	if(unlikely(!method||!val))return false;
	*method=arm_call_method_unknown;
	if(strcasecmp(val,"svc")==0)
		*method=arm_call_method_svc;
	else if(strcasecmp(val,"hvc")==0)
		*method=arm_call_method_hvc;
	else if(strcasecmp(val,"smc")==0)
		*method=arm_call_method_smc;
	else return false;
	return true;
}

const char*arm_esr_ec_to_string(esr_ec ec,const char*def){
	switch(ec){
		case ESR_EC_UNKNOWN:          return "Unknown reason.";
		case ESR_EC_TRAP_WFX:         return "Trapped WFx instruction execution.";
		case ESR_EC_TRAP_MCR_MRC1:    return "Trapped MCR or MRC access";
		case ESR_EC_TRAP_MCRR_MRRC1:  return "Trapped MCRR or MRRC access";
		case ESR_EC_TRAP_MCR_MRC0:    return "Trapped MCR or MRC access";
		case ESR_EC_TRAP_LDC_STC:     return "Trapped LDC or STC access";
		case ESR_EC_TRAP_CPACR:       return "Access to SME, SVE, AdvSIMD or floating-point trapped";
		case ESR_EC_TRAP_VMRS:        return "Trapped VMRS access";
		case ESR_EC_TRAP_PAUTH:       return "Trapped use of a Pointer authentication instruction";
		case ESR_EC_TRAP_LD64B_ST64B: return "Trapped execution of an LD64B or ST64Bx instruction";
		case ESR_EC_TRAP_MCRR_MRRC0:  return "Trapped MRRC access";
		case ESR_EC_BRANCH_TGT_IDENT: return "Branch Target Exception";
		case ESR_EC_ILL_EXEC_STATE:   return "Illegal Execution state";
		case ESR_EC_SVC_AARCH32:      return "SVC instruction execution in AArch32 state";
		case ESR_EC_HVC_AARCH32:      return "HVC instruction execution in AArch32 state";
		case ESR_EC_SMC_AARCH32:      return "SMC instruction execution in AArch32 state";
		case ESR_EC_SVC_AARCH64:      return "SVC instruction execution in AArch64 state";
		case ESR_EC_HVC_AARCH64:      return "HVC instruction execution in AArch64 state";
		case ESR_EC_SMC_AARCH64:      return "SMC instruction execution in AArch64 state";
		case ESR_EC_TRAP_SYS_REG_INS: return "Trapped MSR, MRS or System instruction execution in AArch64 state";
		case ESR_EC_TRAP_SVE_ZEN:     return "Access to SVE functionality trapped";
		case ESR_EC_TRAP_ERET:        return "Trapped ERET, ERETAA, or ERETAB instruction execution";
		case ESR_EC_TSTART:           return "Access to a TSTART instruction at EL0";
		case ESR_EC_FPAC:             return "Pointer Authentication instruction authentication failure";
		case ESR_EC_TRAP_SME:         return "Access to SME functionality trapped";
		case ESR_EC_LOW_EL_INS_ABRT:  return "Instruction Abort from a lower Exception level.";
		case ESR_EC_CUR_EL_INS_ABRT:  return "Instruction Abort taken without a change in Exception level.";
		case ESR_EC_PC_ALIGN:         return "PC alignment fault exception";
		case ESR_EC_LOW_EL_DATA_ABRT: return "Data Abort exception from a lower Exception level.";
		case ESR_EC_CUR_EL_DATA_ABRT: return "Data Abort exception taken without a change in Exception level.";
		case ESR_EC_SP_ALIGN:         return "SP alignment fault exception";
		case ESR_EC_MEM_OPS:          return "Memory Operation Exception";
		case ESR_EC_TRAP_FPE_AARCH32: return "Trapped floating-point exception taken from AArch32 state.";
		case ESR_EC_TRAP_FPE_AARCH64: return "Trapped floating-point exception taken from AArch64 state.";
		case ESR_EC_SERROR:           return "SError exception";
		case ESR_EC_LOW_EL_BREAK:     return "Breakpoint exception from a lower Exception level";
		case ESR_EC_CUR_EL_BREAK:     return "Breakpoint exception taken without a change in Exception level";
		case ESR_EC_LOW_EL_STEP:      return "Software Step exception from a lower Exception level";
		case ESR_EC_CUR_EL_STEP:      return "Software Step exception taken without a change in Exception level";
		case ESR_EC_LOW_EL_WATCH:     return "Watchpoint exception from a lower Exception level";
		case ESR_EC_CUR_EL_WATCH:     return "Watchpoint exception taken without a change in Exception level";
		case ESR_EC_BRK_AARCH32:      return "BKPT instruction execution in AArch32 state";
		case ESR_EC_VEC_AARCH32:      return "Vector Catch exception from AArch32 state";
		case ESR_EC_BRK_AARCH64:      return "BRK instruction execution in AArch64 state";
		default: return def;
	}
}

const char*arm_esr_iss_fsc_to_string(esr_iss_fsc fsc,const char*def){
	switch(fsc){
		case ESR_ISS_FSC_ADDR_SIZE_LN1:   return "Level -1 Address size fault";
		case ESR_ISS_FSC_ADDR_SIZE_L0:    return "Level 0 Address size fault";
		case ESR_ISS_FSC_ADDR_SIZE_L1:    return "Level 1 Address size fault";
		case ESR_ISS_FSC_ADDR_SIZE_L2:    return "Level 2 Address size fault";
		case ESR_ISS_FSC_ADDR_SIZE_L3:    return "Level 3 Address size fault";
		case ESR_ISS_FSC_TRANSLATE_LN1:   return "Level -1 Translation fault";
		case ESR_ISS_FSC_TRANSLATE_L0:    return "Level 0 Translation fault";
		case ESR_ISS_FSC_TRANSLATE_L1:    return "Level 1 Translation fault";
		case ESR_ISS_FSC_TRANSLATE_L2:    return "Level 2 Translation fault";
		case ESR_ISS_FSC_TRANSLATE_L3:    return "Level 3 Translation fault";
		case ESR_ISS_FSC_ACCESS_FLAG_L0:  return "Level 0 Access flag fault";
		case ESR_ISS_FSC_ACCESS_FLAG_L1:  return "Level 1 Access flag fault";
		case ESR_ISS_FSC_ACCESS_FLAG_L2:  return "Level 2 Access flag fault";
		case ESR_ISS_FSC_ACCESS_FLAG_L3:  return "Level 3 Access flag fault";
		case ESR_ISS_FSC_PERMISSION_L0:   return "Level 0 Permission fault";
		case ESR_ISS_FSC_PERMISSION_L1:   return "Level 1 Permission fault";
		case ESR_ISS_FSC_PERMISSION_L2:   return "Level 2 Permission fault";
		case ESR_ISS_FSC_PERMISSION_L3:   return "Level 3 Permission fault";
		case ESR_ISS_FSC_ASYNC_SERR_INT:  return "Asynchronous SError interrupt";
		case ESR_ISS_FSC_SYNC_EXTERN_NO:  return "Not Table Synchronous External abort";
		case ESR_ISS_FSC_SYNC_EXTERN_LN1: return "Level -1 Synchronous External abort";
		case ESR_ISS_FSC_SYNC_EXTERN_L0:  return "Level 0 Synchronous External abort";
		case ESR_ISS_FSC_SYNC_EXTERN_L1:  return "Level 1 Synchronous External abort";
		case ESR_ISS_FSC_SYNC_EXTERN_L2:  return "Level 2 Synchronous External abort";
		case ESR_ISS_FSC_SYNC_EXTERN_L3:  return "Level 3 Synchronous External abort";
		case ESR_ISS_FSC_SYNC_PARITY_NO:  return "Not Table Synchronous parity or ECC error on memory access";
		case ESR_ISS_FSC_SYNC_PARITY_LN1: return "Level -1 Synchronous parity or ECC error on memory access";
		case ESR_ISS_FSC_SYNC_PARITY_L0:  return "Level 0 Synchronous parity or ECC error on memory access";
		case ESR_ISS_FSC_SYNC_PARITY_L1:  return "Level 1 Synchronous parity or ECC error on memory access";
		case ESR_ISS_FSC_SYNC_PARITY_L2:  return "Level 2 Synchronous parity or ECC error on memory access";
		case ESR_ISS_FSC_SYNC_PARITY_L3:  return "Level 3 Synchronous parity or ECC error on memory access";
		case ESR_ISS_FSC_ALIGNMENT:       return "Alignment fault";
		case ESR_ISS_FSC_DEBUG_EVENT:     return "Debug event";
		case ESR_ISS_FSC_GRAN_PROT_NO:    return "Not Table Granule Protection Fault";
		case ESR_ISS_FSC_GRAN_PROT_LN1:   return "Level -1 Granule Protection Fault";
		case ESR_ISS_FSC_GRAN_PROT_L0:    return "Level 0 Granule Protection Fault";
		case ESR_ISS_FSC_GRAN_PROT_L1:    return "Level 1 Granule Protection Fault";
		case ESR_ISS_FSC_GRAN_PROT_L2:    return "Level 2 Granule Protection Fault";
		case ESR_ISS_FSC_GRAN_PROT_L3:    return "Level 3 Granule Protection Fault";
		case ESR_ISS_FSC_TLB_CONFLICT:    return "TLB Conflict";
		case ESR_ISS_FSC_ATOMIC_HW:       return "Unsupported atomic hardware update fault";
		case ESR_ISS_FSC_LOCK_DOWN:       return "Lockdown";
		case ESR_ISS_FSC_EXCL_ATOMIC:     return "Unsupported Exclusive or Atomic access";
		default:return def;
	}
}

