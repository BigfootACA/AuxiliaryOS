/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARM64_GUEST_MACHINE_PRIVATE_H
#define ARM64_GUEST_MACHINE_PRIVATE_H

#include<arch/arm64/guest-machine.h>
#include<arch/arm64/virt-gic.h>
#include<arch/arm64/virt-cpu.h>
#include<arch/arm64/native-debug.h>
#include<kernel/virt/device.h>
#include<kernel/virt/guest-services.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<errno.h>
#include<stdlib.h>

struct arm64_guest_machine{
	virt_vm*vm;
	virt_vcpu*cpu;
	arm_vgic*gic;
	arm64_guest_cpu*model;
	arm64_guest_debug debug;
	arm64_native_debug debug_bank;
	arm64_emulated_pmu pmu;
	virt_device*uart;
	arm64_guest_layout layout;
	unsigned budget;
	unsigned run_flags;
	arm64_guest_result result;
	unsigned rejected_traps;
};

extern int arm64_guest_machine_timer(arm64_guest_machine*machine,arm64_native_state*state);
extern int arm64_guest_machine_sysreg(arm64_guest_machine*machine,arm64_native_state*state,uint64_t esr);
extern int arm64_guest_machine_mmio(arm64_guest_machine*machine,arm64_native_state*state,const virt_exit*exit);
extern int arm64_guest_machine_undefined(arm64_native_state*state);
/* Handle one trapped PMU register. Returns zero after emulating it or
 * injecting the architectural undefined exception, or ENOENT if the encoding
 * is not in the PMU register space.
 */
extern int arm64_guest_pmu_access(
	arm64_emulated_pmu*pmu,arm64_native_state*state,uint16_t reg,unsigned rt,bool write
);

#endif
