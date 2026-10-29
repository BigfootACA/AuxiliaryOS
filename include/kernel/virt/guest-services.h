/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Guest-visible ARM platform services shared by every virt provider.
 *
 * A provider supplies the VM-specific operations; the state machines and
 * encodings live here, so the native and remote engines answer PSCI and
 * timers the same way. Nothing here calls the host's PSCI or timer code.
 */
#ifndef KERNEL_VIRT_GUEST_SERVICES_H
#define KERNEL_VIRT_GUEST_SERVICES_H

#include<defines.h>
#include<stdint.h>

/* Guest power state, as PSCI reports it through AFFINITY_INFO. */
typedef enum virt_guest_power{
	VIRT_GUEST_POWER_OFF,
	VIRT_GUEST_POWER_ON,
	VIRT_GUEST_POWER_SUSPENDED,
}virt_guest_power;

typedef struct virt_guest_psci_ops{
	/* Provider context, usually the VM. */
	void*ctx;
	/* The calling vCPU, which PSCI_CPU_OFF and CPU_SUSPEND apply to. */
	unsigned self;
	/* The ID slot count; describe may report -ENOENT for an absent slot. */
	unsigned(*count)(void*ctx);
	/* MPIDR and power state of one vCPU, or -ENOENT past the last. */
	int(*describe)(void*ctx,unsigned id,uint64_t*mpidr,virt_guest_power*state);
	/* Start a powered-off vCPU at entry with context in x0. */
	int(*power_on)(void*ctx,unsigned id,uint64_t entry,uint64_t context);
	/* Stop the calling vCPU. */
	int(*power_off)(void*ctx,unsigned id);
	/* Enter state-preserving standby, staying awake while an interrupt
	 * line is asserted. */
	int(*suspend)(void*ctx,unsigned id);
	/* The guest asked for SYSTEM_OFF or SYSTEM_RESET. */
	int(*system)(void*ctx,bool reset);
}virt_guest_psci_ops;

/*
 * PSCI 0.2/1.0 dispatcher for one call. args[0..3] are x0..x3 as the guest
 * passed them; on return they hold x0..x3 as the guest sees them. legacy
 * selects the pre-0.2 CPU_ON/CPU_OFF numbers. Returns a provider error for a
 * service that could not be carried out; the guest then sees no answer.
 */
extern int virt_guest_psci_call(const virt_guest_psci_ops*ops,uint32_t function,
	bool legacy,uint64_t*args);

/* True for an HVC/SMC PSCI function number this dispatcher implements. */
extern bool virt_guest_psci_known(uint32_t function,bool legacy);

/* The architected counter and its frequency, read without host PSCI. */
extern uint64_t virt_guest_counter(void);
extern uint64_t virt_guest_counter_hz(void);

#endif
