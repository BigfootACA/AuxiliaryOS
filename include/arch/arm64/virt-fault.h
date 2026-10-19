/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARCH_ARM64_VIRT_FAULT_H
#define ARCH_ARM64_VIRT_FAULT_H

#include<arch/arm64/native-virt.h>

/* Privileged READ/PAR-preserving resolution using effective physical EL1
 * registers. Also valid for active NV1 VA maintenance: READ ignores the
 * AP user bit, XN separation and PAN. The caller authorizes final backing. */
extern int arm64_guest_virtual_ipa(const arm64_native_state*state,const virt_memory_view*memory,uint64_t address,uint64_t*ipa);
extern int arm64_guest_fault_ipa(
	const arm64_native_state*state,const virt_memory_view*memory,
	uint64_t esr,uint64_t far,uint64_t hpfar,uint64_t*ipa
);

#endif
