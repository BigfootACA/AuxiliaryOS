/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_VIRT_STAGE2_H
#define ARCH_ARM64_VIRT_STAGE2_H

#include<stdbool.h>
#include<kernel/virt/memory.h>

typedef struct arm64_stage2 arm64_stage2;

/* Built 4KiB Stage-2 tables retain their complete memory view. Root
 * revocation and validated restoration change installed descriptors. No table or
 * backing page is released until the final reference. A vCPU engine must pin
 * this object and own VMID allocation, CPU quiescence and TLB invalidation. */
extern arm64_stage2*arm64_stage2_create(virt_memory_view*view);
extern arm64_stage2*arm64_stage2_ref(arm64_stage2*stage2);
extern void arm64_stage2_unref(arm64_stage2*stage2);
extern uint64_t arm64_stage2_root(const arm64_stage2*stage2);
extern uint64_t arm64_stage2_control(const arm64_stage2*stage2);
extern int arm64_stage2_cpu_limits(unsigned*ipa_bits);
/* Check the actual current PE, including granule, IPA and output PA limits.
 * The execution engine prevents migration between this check and entry. */
extern int arm64_stage2_check_cpu(const arm64_stage2*stage2);
/* Retire root descriptors without freeing tables/backing; the owner must
 * complete VMID invalidation before any source mapping may be reused. */
extern void arm64_stage2_revoke(arm64_stage2*stage2);
/* Restore only the original immutable view while every backing pin remains
 * valid. No allocation; the owner provides quiescence and VMID invalidation. */
extern int arm64_stage2_restore(arm64_stage2*stage2);
extern int arm64_stage2_lookup(const arm64_stage2*stage2,uint64_t address,unsigned access,uintn_t*physical);
/* Diagnostic AT S12E1R/W in the installed monitor; never executes a guest.
 * Returns the raw PAR, including fault syndromes, with host state restored.
 * ENOTSUP means the physical CPU does not own a suitable EL2 monitor. */
extern int arm64_stage2_probe(const arm64_stage2*stage2,uint64_t address,bool write,uint64_t*par);

#endif
