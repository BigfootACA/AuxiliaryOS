/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef VIRT_CORE_VM_OBJECTS_H
#define VIRT_CORE_VM_OBJECTS_H

#include<kernel/virt/vm.h>
#include<kernel/task/sync.h>

struct virt_vm{
	unsigned refs;
	const virt_engine*engine;
	virt_engine_info info;
	void*backend;
	/* Who publishes this VM over ipcbus: the bus registry that owns it. */
	void*owner;
	virt_vm_owner_ref_fn owner_ref;
	mutex control;
	spinlock lock;
	wait_queue quiescent;
	unsigned active;
	bool updating;
	bool stopped;
	bool destroyed;
	bool revoked;
	unsigned invalidating;
	uint64_t invalidate_epoch;
	int engine_error;
	virt_memory_view*memory;
	virt_vcpu*vcpus;
	size_t owned_size;
	virt_vm*quarantine_next;
};

struct virt_vcpu{
	unsigned refs;
	unsigned busy;
	unsigned id;
	bool stopped;
	virt_vm*vm;
	virt_vcpu*next;
	void*backend;
};

extern const virt_engine*virt_engine_select(virt_engine_kind kind,unsigned ipa_bits,virt_engine_info*info);
extern virt_vm*virt_vm_create_selected(const virt_engine*engine,
	const virt_engine_info*info,unsigned ipa_bits);
extern int virt_vm_install_memory_locked(virt_vm*vm,virt_memory_view*next);
extern virt_vm*virt_vcpu_vm(virt_vcpu*vcpu);

#endif
