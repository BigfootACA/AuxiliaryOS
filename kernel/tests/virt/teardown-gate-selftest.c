/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * VM teardown must set destroyed and take control as a barrier before the
 * CPUs, devices and provider behind it are released. A method arriving
 * after that barrier has to be refused instead of touching freed objects.
 * These two gate helpers need only a mutex and a spinlock, so they can be
 * driven here without a virtualization backend.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/sync.h>
#include<kernel/core/spinlock.h>
#include"../../virt/core/bus-private.h"

static int teardown_gate_selftest(void){
	virt_bus_vm*vm=zalloc(sizeof(*vm));
	int r=0,r2;
	if(!vm)return ENOMEM;
	mutex_init(&vm->control,"virt-teardown-gate-test");
	spinlock_init(&vm->lock);

	/* A live VM admits a method and leaves control held until it unlocks. */
	r2=virt_bus_vm_control_enter(vm);
	if(r2) r=EINVAL;
	else mutex_unlock(&vm->control);

	/* Cleanup marks destroyed and uses control as a barrier. */
	if(virt_bus_vm_begin_destroy(vm))r=EINVAL;
	if(!vm->destroyed||vm->destroying)r=EINVAL;

	/* A method admitted after the barrier is refused and control is free. */
	r2=virt_bus_vm_control_enter(vm);
	if(r2!=ESHUTDOWN)r=EINVAL;
	else if(mutex_lock(&vm->control))r=EINVAL;
	else mutex_unlock(&vm->control);

	free(vm);
	return r;
}

REGISTER_DRIVER_SELFTEST(teardown_gate,"virt-teardown-gate",
	"VM teardown gates in-flight methods with a control barrier",
	teardown_gate_selftest,SELFTEST_DEFAULT);
