/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARCH_ARM64_GUEST_MACHINE_H
#define ARCH_ARM64_GUEST_MACHINE_H

#include<kernel/virt/vm.h>
#include<kernel/fs/filesystem.h>
#include<arch/arm64/emulated-pmu.h>

typedef struct arm64_guest_machine arm64_guest_machine;

typedef struct arm64_guest_layout{
	uint64_t distributor;
	uint64_t cpu_interface;
	uint64_t uart;
	unsigned uart_irq;
	unsigned physical_timer_irq;
	unsigned virtual_timer_irq;
}arm64_guest_layout;

typedef enum arm64_guest_result{
	ARM64_GUEST_RUNNING,
	ARM64_GUEST_SHUTDOWN,
	ARM64_GUEST_RESET,
}arm64_guest_result;

/* One EL1 CPU, with private GICv2, architected timers and a PL011 stream. */
extern arm64_guest_machine*arm64_guest_machine_create(
	virt_vm*vm,virt_vcpu*cpu,const arm64_guest_layout*layout,file*input,file*output
);
extern void arm64_guest_machine_destroy(arm64_guest_machine*machine);
/* Transfer EFI-owned state only after boot services have exited. */
extern int arm64_guest_machine_start(arm64_guest_machine*machine,const arm64_emulated_pmu*pmu);
/* One bounded entry. No memory ownership, host power or host IRQ changes. */
extern int arm64_guest_machine_run(
	arm64_guest_machine*machine,arm64_guest_result*result,bool*provider_exit
);

#endif
