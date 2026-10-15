/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIRT_VM_H
#define KERNEL_VIRT_VM_H

#include<kernel/virt/engine.h>

typedef struct virt_vm virt_vm;
typedef struct virt_vcpu virt_vcpu;

extern virt_vm*virt_vm_create(virt_engine_kind kind,unsigned ipa_bits);
extern virt_vm*virt_vm_ref(virt_vm*vm);
extern void virt_vm_unref(virt_vm*vm);
extern int virt_vm_get_info(const virt_vm*vm,virt_engine_info*info);
/* Old snapshots remain valid after an update, VM stop or VM destruction. */
extern virt_memory_view*virt_vm_memory(virt_vm*vm);
/* NULL removes a slot. Updates freeze new runs and wait for bounded active
 * runs, then install the new engine root before publishing its generation.
 * Failure and interruption preserve the complete old memory view. */
extern int virt_vm_update_slot(virt_vm*vm,unsigned id,const virt_memory_slot*slot);
extern int virt_vm_stop(virt_vm*vm);

extern virt_vcpu*virt_vcpu_create(virt_vm*vm,unsigned id);
extern virt_vcpu*virt_vcpu_ref(virt_vcpu*vcpu);
extern void virt_vcpu_unref(virt_vcpu*vcpu);
extern int virt_vcpu_get_state(virt_vcpu*vcpu,void*state,size_t size);
extern int virt_vcpu_set_state(virt_vcpu*vcpu,const void*state,size_t size);
extern int virt_vcpu_run(virt_vcpu*vcpu,unsigned budget_us,virt_exit*exit);
extern void virt_vcpu_stop(virt_vcpu*vcpu);

#endif
