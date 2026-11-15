/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/engine.h>
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<kernel/virt/platform.h>
#include<kernel/virt/guest-services.h>
#include<arch/arm64/platform.h>
#include<errno.h>
#include <arch/arm64/virt-fault.h>
#include "native-objects.h"

/* The guest layout this provider maps: a GICv3 window with one
 * redistributor pair per vCPU below the device aperture, and RAM at the
 * default base. Every window is a guest address, never a host one. */
static const char*const native_memory_models[]={"host"};
static const char*const native_boot_formats[]={"image","raw"};
static virt_platform native_platform={
	.architecture="arm64",
	.provider="arm64-nvhe",
	.max_vcpus=64,
	.min_ipa_bits=VIRT_MEMORY_MIN_IPA_BITS,
	.max_ipa_bits=48,
	.max_memory_size=128ULL<<20,
	.run_model="bounded",
	.max_budget_us=ARM64_NATIVE_MAX_BUDGET_US,
	.page_size=4096,
	.allocation_alignment=2ULL<<20,
	.image_alignment=2ULL<<20,
	.dtb_capacity=1ULL<<20,
	.ram_base_min=0x40000000,
	.ram_base_max=0x40000000,
	.ram_base_default=0x40000000,
	.ram_alignment=2ULL<<20,
	.shared_alignment=2ULL<<20,
	.shared_min_size=2ULL<<20,
	.shared_max_size=128ULL<<20,
	.max_devices=64,
	.mmio_base=0x09000000,
	.mmio_size=0x01000000,
	.mmio_alignment=0x10000,
	.gic={.version=3,.dist_base=0x08000000,.dist_size=0x10000,
		.redist_base=0x080a0000,.redist_size=0x0800000,.redist_stride=0x20000},
	.spi_first=32,.spi_count=224,
	.psci_conduit="hvc",
	.timer_ppis={29,30,27,26},
	.timer_flags={4,4,4,4},
	.memory_models=native_memory_models,.memory_models_count=1,
	.default_memory_model="host",
	.boot_formats=native_boot_formats,.boot_formats_count=2,
};
REGISTER_VIRT_PLATFORM(native,native_platform);

static int native_probe_common(virt_engine_info*info){
	unsigned ipa_bits;
	int result=arm64_native_probe(&ipa_bits);
	if(result)return result;
	*info=(virt_engine_info){
		.platform=&native_platform,
		.architecture=VIRT_ARCH_ARM64,
		.capabilities=VIRT_CAP_STATE,
		.features=VIRT_ENGINE_BOUNDED_RUN|VIRT_ENGINE_SHARED_TRANSLATION|VIRT_ENGINE_REPLACE_MEMORY|
			VIRT_ENGINE_FP_STATE|VIRT_ENGINE_INVALIDATE_MEMORY|VIRT_ENGINE_CPU_IRQ_LINES|
			VIRT_ENGINE_UNCHANGED_TRANSLATION_WRITES|VIRT_ENGINE_HVC_EXIT,
		.max_vcpus=ARM64_NATIVE_MAX_VCPUS,
		.min_ipa_bits=VIRT_MEMORY_MIN_IPA_BITS,
		.max_ipa_bits=ipa_bits,
		.max_budget_us=ARM64_NATIVE_MAX_BUDGET_US,
		.state_size=sizeof(arm64_native_state),
	};
	hyp_info hyp;
	bool monitor=!hyp_get_info(&hyp);
	if(monitor&&(hyp.features&HYP_FEATURE_GIC_TRAPS))info->features|=VIRT_ENGINE_ARM_GIC_SYSREGS;
	if(monitor&&(hyp.features&HYP_FEATURE_NATIVE_POU))info->features|=VIRT_ENGINE_ARM64_NATIVE_POU;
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
	uint64_t counter=virt_guest_counter_hz();
	native_platform.counter_hz=counter?counter:1;
	return 0;
}

static int native_probe(virt_engine_info*info){
	if(arm64_host_is_vhe())return ENOTSUP;
	return native_probe_common(info);
}

extern virt_platform arm64_vhe_platform;

static int vhe_probe(virt_engine_info*info){
	if(!arm64_host_is_vhe())return ENOTSUP;
	int result=native_probe_common(info);
	if(result)return result;
	info->platform=&arm64_vhe_platform;
	arm64_vhe_platform.counter_hz=virt_guest_counter_hz();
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

static int native_boot_vcpu(void *backend, const virt_boot *boot)
{
	arm64_native_state state = { 0 };
	arm64_native_vcpu *cpu = backend;
	state.pc = boot->entry;
	state.x[0] = boot->address + boot->dtb_offset;
	state.pstate = ARM64_NATIVE_PSTATE_EL1H | 0x3c0;
	state.sys[NATIVE_SCTLR] = 0x30d00800;
	state.sys[NATIVE_MPIDR] = (UINT64_C(1) << 31) | cpu->id;
	cpu->frontend_mmio = false;
	return arm64_native_vcpu_set_state(cpu, &state);
}

static uint64_t native_bus_value(uint64_t value, unsigned width, bool big)
{
	if (!big)
		return value;
	switch (width) {
	case 2:
		return __builtin_bswap16(value);
	case 4:
		return __builtin_bswap32(value);
	case 8:
		return __builtin_bswap64(value);
	default:
		return value & 255;
	}
}

static int native_frontend_exit(void *backend, virt_exit *exit)
{
	arm64_native_vcpu *cpu = backend;
	arm64_native_state state;
	uint64_t esr = exit->arm64.esr, address;
	if (exit->reason != VIRT_EXIT_FAULT && exit->reason != VIRT_EXIT_MMIO &&
	    exit->reason != VIRT_EXIT_HVC && exit->reason != VIRT_EXIT_SMC)
		return 0;
	int error = arm64_native_vcpu_get_state(cpu, &state);
	if (error)
		return error;
	if (exit->reason == VIRT_EXIT_HVC || exit->reason == VIRT_EXIT_SMC) {
		if ((uint32_t)state.x[0] == 0x84000008) {
			exit->reason = VIRT_EXIT_SHUTDOWN;
			return 0;
		}
		return ENOTSUP;
	}
	if ((esr >> 26) != 0x24 || !(esr & (UINT64_C(1) << 24)))
		return 0;
	error = arm64_guest_fault_ipa(&state, cpu->vm->memory, esr,
				      exit->arm64.far, exit->arm64.hpfar,
				      &address);
	if (error)
		return error;
	unsigned reg = (esr >> 16) & 31, width = 1U << ((esr >> 22) & 3);
	bool big = state.sys[NATIVE_SCTLR] &
		   (UINT64_C(1) << ((state.pstate & 31) == 0 ? 24 : 25));
	cpu->frontend_mmio = true;
	cpu->frontend_esr = esr;
	exit->reason = VIRT_EXIT_MMIO;
	exit->mmio.address = address;
	exit->mmio.size = width;
	exit->mmio.write = !!(esr & 64);
	exit->mmio.data =
		native_bus_value(reg == 31 ? 0 : state.x[reg], width, big);
	return 0;
}

static int native_complete_mmio(void *backend, uint64_t data, bool fault)
{
	arm64_native_vcpu *cpu = backend;
	arm64_native_state state;
	if (!cpu->frontend_mmio || fault)
		return EINVAL;
	int error = arm64_native_vcpu_get_state(cpu, &state);
	if (error)
		return error;
	uint64_t esr = cpu->frontend_esr;
	unsigned reg = (esr >> 16) & 31, width = 1U << ((esr >> 22) & 3);
	if (!(esr & 64) && reg != 31) {
		bool big =
			state.sys[NATIVE_SCTLR] &
			(UINT64_C(1) << ((state.pstate & 31) == 0 ? 24 : 25));
		data = native_bus_value(data, width, big);
		unsigned shift = 64 - width * 8;
		data = (data << shift) >> shift;
		if (esr & (UINT64_C(1) << 21))
			data = (int64_t)(data << shift) >> shift;
		state.x[reg] = esr & (UINT64_C(1) << 15) ? data :
							   (uint32_t)data;
	}
	state.pc += 4;
	error = arm64_native_vcpu_set_state(cpu, &state);
	if (!error)
		cpu->frontend_mmio = false;
	return error;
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

#define NATIVE_ENGINE_OPS(_probe)                              \
	{                                                      \
		.probe = _probe,                               \
		.create_vm = native_create_vm,                 \
		.destroy_vm = native_destroy_vm,               \
		.replace_memory = native_replace_memory,       \
		.invalidate_memory = native_invalidate_memory, \
		.create_vcpu = native_create_vcpu,             \
		.destroy_vcpu = native_destroy_vcpu,           \
		.get_state = native_get_state,                 \
		.set_state = native_set_state,                 \
		.boot_vcpu = native_boot_vcpu,                 \
		.frontend_exit = native_frontend_exit,         \
		.complete_mmio = native_complete_mmio,         \
		.get_state_group = native_get_state_group,     \
		.set_state_group = native_set_state_group,     \
		.run = native_run,                             \
		.run_flags = native_run_flags,                 \
		.stop = native_stop,                           \
		.set_interrupt = native_interrupt,             \
	}

static const virt_engine_ops native_ops=NATIVE_ENGINE_OPS(native_probe);
const virt_engine_ops arm64_vhe_ops=NATIVE_ENGINE_OPS(vhe_probe);

static const virt_engine native_engine={
	.name="arm64-nvhe",
	.kind=VIRT_ENGINE_ARM64_NVHE,
	.priority=50,
	.ops=&native_ops,
};

REGISTER_VIRT_ENGINE(native_engine);
