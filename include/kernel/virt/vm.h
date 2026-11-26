/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIRT_VM_H
#define KERNEL_VIRT_VM_H

#include<kernel/virt/engine.h>

typedef struct virt_vm virt_vm;
typedef struct virt_vcpu virt_vcpu;
typedef void*(*virt_vm_owner_ref_fn)(void*owner);

extern virt_vm*virt_vm_create(virt_engine_kind kind,unsigned ipa_bits);
/* The owner that publishes this VM, such as the ipcbus frontend, so a
 * device or binding reached through the core can find its registry. */
extern void virt_vm_set_owner(virt_vm*vm,void*owner);
extern void virt_vm_set_owner_ref(virt_vm*vm,virt_vm_owner_ref_fn ref);
extern void*virt_vm_owner(const virt_vm*vm);
extern void*virt_vm_owner_ref(virt_vm*vm);
extern virt_vm*virt_vm_ref(virt_vm*vm);
extern void virt_vm_unref(virt_vm*vm);
/* Failed final teardown keeps the complete VM owner in quarantine until a
 * retry confirms that the provider has released it. */
extern unsigned virt_vm_quarantine_count(void);
extern int virt_vm_retry_quarantine(void);
extern int virt_vm_get_info(const virt_vm*vm,virt_engine_info*info);
/* Old snapshots remain valid after an update, VM stop or VM destruction. */
extern virt_memory_view*virt_vm_memory(virt_vm*vm);
/* NULL removes a slot. Updates freeze new runs and wait for bounded active
 * runs, then install the new engine root before publishing its generation.
 * Failure and interruption preserve the complete old memory view. */
extern int virt_vm_update_slot(virt_vm*vm,unsigned id,const virt_memory_slot*slot);
extern int virt_vm_replace_memory(virt_vm*vm,virt_memory_view*expected,virt_memory_view*next);
/* Reopen the current immutable view after paired invalidation without
 * changing its generation. Invalid pins and stale/foreign views are refused;
 * active runs are quiesced using the ordinary publication transaction. */
extern int virt_vm_rearm_memory(virt_vm*vm,virt_memory_view*expected);
/* Nonblocking paired admission exclusion and synchronous secondary-TLB
 * retirement. end never restores a root; publish valid pins or explicitly
 * rearm the same still-valid immutable view after the final end. */
extern int virt_vm_invalidate_start(virt_vm*vm);
extern void virt_vm_invalidate_end(virt_vm*vm);
extern bool virt_vm_memory_revoked(virt_vm*vm);
extern int virt_vm_stop(virt_vm*vm);
extern int virt_vm_capability(const virt_vm*vm,virt_capability capability);
extern int virt_vm_alloc_memory(virt_vm*vm,size_t size);
extern int virt_vm_memory_range(virt_vm*vm,size_t offset,size_t size);
extern int virt_vm_copy_memory(virt_vm*vm,size_t offset,void*data,size_t size,bool write);
extern int virt_vm_boot(virt_vm*vm,const virt_boot*boot);
extern int virt_vm_reset(virt_vm*vm);
extern int virt_vm_reclaim_memory(virt_vm*vm);
/* Final teardown returns an error while remote ownership is still uncertain. */
extern int virt_vm_shutdown(virt_vm*vm);
extern int virt_vm_doorbell(virt_vm*vm,unsigned label,uint64_t flags);
/* Route one guest SPI, or ENOTSUP when the provider has no interrupt
 * controller to route it through. */
extern int virt_vm_irq_level(virt_vm*vm,unsigned intid,bool asserted);
extern int virt_vcpu_complete_mmio(virt_vcpu*vcpu,uint64_t data,bool fault);
extern int virt_vcpu_boot(virt_vcpu *vcpu, const virt_boot *boot);
extern int virt_vcpu_frontend_exit(virt_vcpu *vcpu, virt_exit *exit);

extern virt_vcpu*virt_vcpu_create(virt_vm*vm,unsigned id);
extern virt_vm*virt_vcpu_vm(virt_vcpu*vcpu);
extern virt_vcpu*virt_vcpu_ref(virt_vcpu*vcpu);
extern void virt_vcpu_unref(virt_vcpu*vcpu);
extern int virt_vcpu_get_state(virt_vcpu*vcpu,void*state,size_t size);
extern int virt_vcpu_set_state(virt_vcpu*vcpu,const void*state,size_t size);
/* Groups are serialized against all other state access and run. Setting a
 * group does not clear cancellation or modify the base register bank. */
extern int virt_vcpu_get_state_group(virt_vcpu*vcpu,virt_state_group group,void*state,size_t size);
extern int virt_vcpu_set_state_group(virt_vcpu*vcpu,virt_state_group group,const void*state,size_t size);
extern int virt_vcpu_run(virt_vcpu*vcpu,unsigned budget_us,virt_exit*exit);
/* Flags apply only to this call; an unsupported policy returns ENOTSUP. */
extern int virt_vcpu_run_flags(virt_vcpu*vcpu,unsigned budget_us,unsigned flags,virt_exit*exit);
extern void virt_vcpu_stop(virt_vcpu*vcpu);
extern int virt_vcpu_set_interrupt(virt_vcpu*vcpu,virt_cpu_line line,bool asserted);

#endif
