/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/engine.h>
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<errno.h>

static int native_probe(virt_engine_info*info){
	unsigned ipa_bits;
	int result=arm64_native_probe(&ipa_bits);
	if(result)return result;
	*info=(virt_engine_info){
		.architecture=VIRT_ARCH_ARM64,
		.capabilities=VIRT_CAP_STATE,
		.features=VIRT_ENGINE_BOUNDED_RUN|VIRT_ENGINE_SHARED_TRANSLATION|VIRT_ENGINE_REPLACE_MEMORY|
			VIRT_ENGINE_FP_STATE|VIRT_ENGINE_INVALIDATE_MEMORY|VIRT_ENGINE_CPU_IRQ_LINES|VIRT_ENGINE_UNCHANGED_TRANSLATION_WRITES,
		.max_vcpus=ARM64_NATIVE_MAX_VCPUS,
		.min_ipa_bits=VIRT_MEMORY_MIN_IPA_BITS,
		.max_ipa_bits=ipa_bits,
		.max_budget_us=ARM64_NATIVE_MAX_BUDGET_US,
		.state_size=sizeof(arm64_native_state),
	};
	hyp_info hyp;
	bool monitor=!hyp_get_info(&hyp);
	if(monitor&&(hyp.features&HYP_FEATURE_GIC_TRAPS))info->features|=VIRT_ENGINE_ARM_GIC_SYSREGS;
	if(arm64_native_has_nv_el2()){
		info->features|=VIRT_ENGINE_ARM64_NV_EL2;
		if(monitor&&(hyp.features&HYP_FEATURE_NV_TRANSLATION_READS))info->features|=VIRT_ENGINE_ARM64_NV_TRANSLATION_READS;
		if(monitor&&(hyp.features&HYP_FEATURE_NV_AT))info->features|=VIRT_ENGINE_ARM64_NV_AT;
		if(monitor&&(hyp.features&HYP_FEATURE_NV_REGISTERS))info->features|=VIRT_ENGINE_ARM64_NV_REGISTERS;
		if(monitor&&(hyp.features&HYP_FEATURE_NV_SCTLR_WRITES))info->features|=VIRT_ENGINE_ARM64_NV_SCTLR_WRITES;
		if(monitor&&(hyp.features&HYP_FEATURE_NV_ZERO_VBAR))info->features|=VIRT_ENGINE_ARM64_NV_ZERO_VBAR;
		if(monitor&&(hyp.features&HYP_FEATURE_NV_RESTORE_VBAR))info->features|=VIRT_ENGINE_ARM64_NV_RESTORE_VBAR;
		if(monitor&&(hyp.features&HYP_FEATURE_NV_CONTEXT))info->features|=VIRT_ENGINE_ARM64_NV_CONTEXT;
		if(monitor&&(hyp.features&HYP_FEATURE_NV_LOWER_CONTROLS))info->features|=VIRT_ENGINE_ARM64_NV_LOWER_CONTROLS;
		unsigned fault_support=HYP_FEATURE_FIXUPS|HYP_FEATURE_NV_AT_TRANSLATION_FAULTS;
		if(monitor&&(hyp.features&fault_support)==fault_support)info->features|=VIRT_ENGINE_ARM64_NV_AT_TRANSLATION_FAULTS;
	}
	if(arm64_native_has_nv_fault_traps())info->features|=VIRT_ENGINE_ARM64_NV_FAULT_TRAPS;
	return 0;
}

static int native_create_vm(virt_memory_view*memory,void**backend){
	arm64_native_vm*vm=arm64_native_vm_create(memory);
	if(!vm)return errno?:ENOMEM;
	*backend=vm;
	return 0;
}

static int native_destroy_vm(void*backend){
	arm64_native_vm_unref(backend);
	return 0;
}

static int native_replace_memory(void*backend,virt_memory_view*memory){
	return arm64_native_vm_replace_memory(backend,memory);
}

static int native_invalidate_memory(void*backend){
	return arm64_native_vm_invalidate(backend);
}

static int native_create_vcpu(void*vm,unsigned id,void**backend){
	arm64_native_vcpu*vcpu=arm64_native_vcpu_create(vm,id);
	if(!vcpu)return errno?:ENOMEM;
	*backend=vcpu;
	return 0;
}

static void native_destroy_vcpu(void*backend){
	arm64_native_vcpu_unref(backend);
}

static int native_get_state(void*backend,void*state){
	return arm64_native_vcpu_get_state(backend,state);
}

static int native_set_state(void*backend,const void*state){
	return arm64_native_vcpu_set_state(backend,state);
}

static int native_run_flags(void*backend,unsigned budget_us,unsigned flags,virt_exit*exit){
	arm64_native_exit native;
	int result=arm64_native_vcpu_run_flags(backend,budget_us,flags,&native);
	if(result)return result;
	switch(native.reason){
		case NATIVE_EXIT_NONE: exit->reason=VIRT_EXIT_NONE;break;
		case NATIVE_EXIT_HVC: exit->reason=VIRT_EXIT_HVC;break;
		case NATIVE_EXIT_SMC: exit->reason=VIRT_EXIT_SMC;break;
		case NATIVE_EXIT_MMIO: exit->reason=VIRT_EXIT_MMIO;break;
		case NATIVE_EXIT_SYSREG: exit->reason=VIRT_EXIT_SYSREG;break;
		case NATIVE_EXIT_WFI: exit->reason=VIRT_EXIT_WFI;break;
		case NATIVE_EXIT_WFE: exit->reason=VIRT_EXIT_WFE;break;
		case NATIVE_EXIT_INTERRUPT: exit->reason=VIRT_EXIT_INTERRUPT;break;
		case NATIVE_EXIT_TIMESLICE: exit->reason=VIRT_EXIT_TIMESLICE;break;
		case NATIVE_EXIT_FAULT: exit->reason=VIRT_EXIT_FAULT;break;
		case NATIVE_EXIT_CANCELLED: exit->reason=VIRT_EXIT_CANCELLED;break;
		case NATIVE_EXIT_INTERNAL: exit->reason=VIRT_EXIT_INTERNAL;break;
		case NATIVE_EXIT_ERET: exit->reason=VIRT_EXIT_ERET;break;
		default: exit->reason=VIRT_EXIT_INTERNAL;break;
	}
	exit->arm64.esr=native.esr;
	exit->arm64.far=native.far;
	exit->arm64.hpfar=native.hpfar;
	exit->arm64.vector=native.vector;
	return 0;
}

static int native_get_state_group(void*backend,virt_state_group group,void*state,size_t size){
	return arm64_native_vcpu_get_state_group(backend,group,state,size);
}

static int native_set_state_group(void*backend,virt_state_group group,const void*state,size_t size){
	return arm64_native_vcpu_set_state_group(backend,group,state,size);
}

static int native_run(void*backend,unsigned budget_us,virt_exit*exit){
	return native_run_flags(backend,budget_us,0,exit);
}

static void native_stop(void*backend){
	arm64_native_vcpu_stop(backend);
}

static int native_interrupt(void*backend,virt_cpu_line line,bool asserted){
	return arm64_native_vcpu_set_interrupt(backend,line,asserted);
}

static const virt_engine_ops native_ops={
	.probe=native_probe,
	.create_vm=native_create_vm,
	.destroy_vm=native_destroy_vm,
	.replace_memory=native_replace_memory,
	.invalidate_memory=native_invalidate_memory,
	.create_vcpu=native_create_vcpu,
	.destroy_vcpu=native_destroy_vcpu,
	.get_state=native_get_state,
	.set_state=native_set_state,
	.get_state_group=native_get_state_group,
	.set_state_group=native_set_state_group,
	.run=native_run,
	.run_flags=native_run_flags,
	.stop=native_stop,
	.set_interrupt=native_interrupt,
};

static const virt_engine native_engine={
	.name="arm64-nvhe",
	.kind=VIRT_ENGINE_ARM64_NVHE,
	.priority=50,
	.ops=&native_ops,
};

REGISTER_VIRT_ENGINE(native_engine);
