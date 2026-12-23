/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_KEXEC_RUNTIME_MAP_H
#define KERNEL_TESTS_KEXEC_RUNTIME_MAP_H

#include"physical-probe.h"
#include<kernel/mm/pinned.h>
#include"../../../uefi/retained/image/retained-state.h"

/* Pre-SVAM identity plus virtual page tables and a post-SVAM virtual-only view
 * that enforces the armed RX/RW/XN attributes of all retained regions. */
extern mm_pinned_region*kexec_probe_runtime_map(
	kexec_physical_probe*probe,const efi_retained_state*state,bool el2,bool identity,uint64_t*root,uint64_t*tcr
);

#endif
