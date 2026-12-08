/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/soc/cpu.h>

static int efi_cpu0_lend_selftest(void){
	task*self=task_current();
	int previous=-1,error;
	bool exclusive=false,moved=false;
	if(!self||self->is_idle)return ENOTSUP;
	if(!cpus_virt_map[0]||!cpus_virt_map[1]||
		cpus_virt_map[0]->status!=CPU_RUNNING||
		cpus_virt_map[1]->status!=CPU_RUNNING)return 0;
	if((error=task_get_cpu_binding(self,&previous)))return error;
	if((error=task_bind_cpu(self,0)))return error;
	while(cpu_get_current()!=cpus_virt_map[0])task_yield();
	if((error=task_bind_cpu(self,-1)))goto restore;
	if((error=sched_cpu_set_exclusive(0,true)))goto restore;
	exclusive=true;
	/* The old fast path kept an unbound task on an exclusive CPU when no
	 * ready work was local.  A native EFI call must leave that CPU to the
	 * bound firmware owner instead. */
	task_yield();
	moved=cpu_get_current()!=cpus_virt_map[0];
	error=moved?0:EIO;
	if(!moved)log_error("FAIL: an unbound task remained on exclusive CPU0");
restore:
	if(exclusive)(void)sched_cpu_set_exclusive(0,false);
	(void)task_bind_cpu(self,previous);
	return error;
}

REGISTER_SELFTEST(
	efi_cpu0_lend,"efi-cpu0-lend","sched_selftest",
	"CPU0 lending moves unbound work to a secondary CPU",efi_cpu0_lend_selftest,
	SELFTEST_DEFAULT
);
