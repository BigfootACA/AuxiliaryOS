/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_HYP_SPACE_H
#define ARCH_ARM64_HYP_SPACE_H

#include<kernel/virt/memory.h>
#include<hyp.h>

typedef struct arm64_hyp_space arm64_hyp_space;

/* Each space owns a command page and retains an optional pinned CPU context
 * of at most HYP_SCOPE_CONTEXT_MAX bytes. EL2 maps only these owned pages and
 * its dedicated monitor text, RO/NX tables and data/stacks, at VA=PA with WB coherency and W^X.
 * Tables are immutable and are never themselves mapped into EL2. */
extern arm64_hyp_space*arm64_hyp_space_create(mm_pinned_region*context);
extern arm64_hyp_space*arm64_hyp_space_ref(arm64_hyp_space*space);
extern void arm64_hyp_space_unref(arm64_hyp_space*space);
extern uint64_t arm64_hyp_space_root(const arm64_hyp_space*space);
extern uint64_t arm64_hyp_space_control(const arm64_hyp_space*space);
extern int arm64_hyp_space_lookup(const arm64_hyp_space*space,uint64_t address,unsigned access,uintn_t*physical);
/* Runs a bounded returning monitor request with host IRQs locally masked.
 * The host's EL2 MMU/control/PAR state is restored before returning. Calls on
 * one instance never overlap (EBUSY); independent instances run in parallel.
 * Return value is the transport errno, data->res.error the operation errno. */
extern int arm64_hyp_space_call(arm64_hyp_space*space,hyp_call_data*data);

#endif
