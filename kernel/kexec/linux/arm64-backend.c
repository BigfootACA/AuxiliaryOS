/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"linux-private.h"
#include<kernel/core/kexec-arm64.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/irq-retirement.h>
#include<kernel/soc/cpu-power.h>
#include<kernel/task/handoff.h>
#include<platform.h>

typedef struct kexec_linux_machine{
	kexec_arm64_handoff*architecture;
	sched_handoff*scheduler;
	cpu_shutdown_plan*cpus;
	device_handoff_plan*devices;
	irq_retirement_state interrupts;
	bool devices_offline;
}kexec_linux_machine;

static int prepare(kexec_plan*plan,void*context){
	kexec_linux_image*image=context;
	kexec_linux_machine*machine=zalloc(sizeof(*machine));
	if(!machine)return ENOMEM;
	image->machine=machine;
	image->step="scheduler prepare";
	machine->scheduler=sched_handoff_prepare();
	if(!machine->scheduler)return errno?:ENOMEM;
	image->step="CPU shutdown prepare";
	machine->cpus=cpu_shutdown_prepare();
	if(!machine->cpus)return errno?:ENOTSUP;
	int error=cpu_shutdown_arm(machine->cpus,machine->scheduler);
	if(error)return error;
	/* Offline devices remove their children, which a captured plan forbids. */
	image->step="device offline";
	if((error=device_handoff_take_offline()))return error;
	machine->devices_offline=true;
	image->step="device prepare";
	machine->devices=device_handoff_prepare_timeout(1000);
	if(!machine->devices)return errno?:ENOTSUP;
	image->step="interrupt capture";
	if((error=irq_retirement_capture(&machine->interrupts)))return error;
	image->step="entry prepare";
	return kexec_arm64_prepare(plan,&machine->architecture);
}

static int quiesce(kexec_plan*plan,void*context){
	(void)plan;
	kexec_linux_image*image=context;
	kexec_linux_machine*machine=image->machine;
	image->step="scheduler reservation";
	int error=sched_handoff_begin(machine->scheduler,1000);
	if(error)return error;
	image->step="task freeze";
	if((error=sched_handoff_freeze(machine->scheduler,1000)))return error;
	image->step="device drain";
	if((error=device_handoff_drain_timeout(machine->devices,1000)))return error;
	image->step="memory seal";
	return 0;
}

static void rollback(kexec_plan*plan,void*context){
	(void)plan;
	kexec_linux_machine*machine=((kexec_linux_image*)context)->machine;
	if(!machine)return;
	if(machine->devices)(void)device_handoff_cancel(machine->devices);
	if(machine->scheduler)(void)sched_handoff_cancel(machine->scheduler);
}

static void release(kexec_plan*plan,void*context){
	(void)plan;
	kexec_linux_image*image=context;
	kexec_linux_machine*machine=image->machine;
	if(!machine)return;
	irq_retirement_release(&machine->interrupts);
	if(machine->devices)(void)device_handoff_destroy(machine->devices);
	if(machine->scheduler)(void)sched_handoff_cancel(machine->scheduler);
	if(machine->cpus)(void)cpu_shutdown_destroy(machine->cpus);
	if(machine->scheduler)(void)sched_handoff_destroy(machine->scheduler);
	kexec_arm64_release(machine->architecture);
	if(machine->devices_offline)device_handoff_bring_online();
	image->machine=NULL;
	free(machine);
}

static void commit(kexec_plan*plan,void*context){
	(void)plan;
	kexec_linux_machine*machine=((kexec_linux_image*)context)->machine;
	PANIC_IF(device_handoff_stop(machine->devices),"native kexec device stop failed");
	PANIC_IF(sched_handoff_commit(machine->scheduler),"native kexec scheduler commit failed");
	PANIC_IF(cpu_shutdown_execute(machine->cpus,1000),"native kexec could not confirm CPU_OFF");
	arm_disable_exceptions();
	PANIC_IF(irq_retirement_stop(&machine->interrupts),"native kexec interrupt retirement failed");
	kexec_arm64_enter(machine->architecture);
}

const kexec_backend_ops kexec_linux_backend={
	.name="linux-arm64-native",
	.capabilities=KEXEC_BACKEND_ARM64_IMAGE|KEXEC_BACKEND_ARM64_RAW|KEXEC_BACKEND_EL1|KEXEC_BACKEND_EL2|KEXEC_BACKEND_STOP_CPUS|
		KEXEC_BACKEND_STOP_DMA|KEXEC_BACKEND_STOP_TASKS|KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF,
	.prepare=prepare,
	.quiesce=quiesce,
	.rollback=rollback,
	.release=release,
	.commit=commit,
};
