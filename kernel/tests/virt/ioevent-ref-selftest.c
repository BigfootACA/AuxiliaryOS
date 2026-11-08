/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The vCPU worker walks the ioevent list without vm->control, while Unbind
 * and teardown free a binding as soon as they unlink it. Dispatch therefore
 * has to hold an eventfd reference across the signal: free the binding in
 * between and the counter must still be alive to signal. This needs only a
 * spinlock and an eventfd, so it runs without a virtualization backend.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/eventfd.h>
#include<kernel/core/spinlock.h>
#include"../../virt/core/bus-private.h"

static int ioevent_ref_selftest(void){
	virt_bus_vm*vm=zalloc(sizeof(*vm));
	virt_ioevent_binding*b=zalloc(sizeof(*b));
	virt_mmio_access access={
		.address=0x09000000,.data=0,.width=4,.write=true,
	};
	file*event,*held=NULL;
	bool extra_ref=false,unbound=false;
	uint64_t value=0;
	int r=EINVAL;
	if(!vm||!b)goto out;
	spinlock_init(&vm->ioevent_lock);
	event=eventfd_file_new(0);
	if(!event)goto out;
	b->address=access.address;
	b->width=access.width;
	b->event=event;
	vm->ioevents=b;

	/* Dispatch takes a reference before the binding can be unlinked. */
	held=virt_bus_ioevent_event_ref(vm,&access);
	if(held!=event)goto out;
	extra_ref=file_ref_count(event)==2;
	if(!extra_ref)goto out;

	/* Model a concurrent Unbind: unlink, drop the binding's ref, free it. */
	{
		uintn_t flags=spinlock_lock_irqsave(&vm->ioevent_lock);
		vm->ioevents=NULL;
		spinlock_unlock_irqrestore(&vm->ioevent_lock,flags);
	}
	file_unref(event);
	free(b);
	b=NULL;
	unbound=true;

	/* The counter survived on the dispatch reference and still signals. */
	if(!eventfd_signal(held,1)&&!eventfd_take(held,&value)&&value==1&&
		eventfd_is_file(held))r=0;
out:
	/* Drop the binding's own reference unless the unbind already did. */
	if(b&&b->event&&!unbound)file_unref(b->event);
	if(b)free(b);
	/* The dispatch reference exists only on the fixed path. */
	if(extra_ref&&held)file_unref(held);
	free(vm);
	return r;
}

REGISTER_DRIVER_SELFTEST(ioevent_ref,"virt-ioevent-ref",
	"ioevent dispatch keeps its eventfd alive across a concurrent unbind",
	ioevent_ref_selftest,SELFTEST_DEFAULT);
