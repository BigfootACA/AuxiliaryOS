/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"handoff-test-private.h"

typedef struct migration_probe{
	completion busy;
	sched_handoff*token;
	int result;
	bool release;
}migration_probe;

static int occupy_bsp(void*context){
	migration_probe*probe=context;
	complete(&probe->busy);
	/* Timer IRQs still run, but a kernel context does not yield here. */
	selftest_wait_while(!__atomic_load_n(&probe->release,__ATOMIC_ACQUIRE))cpu_relax();
	return 0;
}

static int migrate_owner(void*context){
	migration_probe*probe=context;
	probe->token=sched_handoff_prepare();
	probe->result=probe->token?sched_handoff_begin(probe->token,20):ENOMEM;
	if(!probe->result)sched_handoff_cancel(probe->token);
	return 0;
}

void handoff_migration_timeout_test(void){
	int ap=-1,previous=-1;
	for(unsigned i=1;i<ARRAY_SIZE(cpus_virt_map);i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING){
		ap=i;
		break;
	}
	if(ap<0)return;
	migration_probe probe={.result=EINPROGRESS};
	completion_init(&probe.busy,"handoff-busy-bsp");
	(void)task_get_cpu_binding(task_current(),&previous);
	if(!handoff_check(!task_bind_cpu(task_current(),ap),"bind the timeout observer outside the BSP"))return;
	selftest_wait_while(cpu_get_current()->index!=(unsigned)ap)task_yield();
	task*busy=task_create_kernel_ex("handoff-busy-bsp",occupy_bsp,&probe,TASK_PRIORITY_DEFAULT,false);
	task*owner=task_create_kernel_ex("handoff-timeout-owner",migrate_owner,&probe,TASK_PRIORITY_DEFAULT,false);
	bool busy_started=false,owner_started=false;
	if(!handoff_check(busy&&owner,"prepare occupied BSP and migration timeout threads"))goto done;
	busy_started=!task_bind_cpu(busy,0)&&!task_start(busy);
	if(!handoff_check(busy_started,"start the bounded BSP occupation"))goto done;
	if(!handoff_check(!selftest_wait_completion(&probe.busy),"BSP occupation has actually begun"))goto done;
	owner_started=!task_bind_cpu(owner,ap)&&!task_start(owner);
	if(!handoff_check(owner_started,"start the owner on a secondary CPU"))goto done;
	handoff_check(!task_join(owner,NULL),"timer timeout restores a runnable owner even while BSP cannot schedule it");
	owner=NULL;
	owner_started=false;
	handoff_check(probe.result==ETIMEDOUT,"BSP migration timeout returns its error without waiting for BSP completion");
	if(probe.token){
		sched_handoff_info info;
		handoff_check(
			!sched_handoff_query(probe.token,&info)&&info.state==SCHED_HANDOFF_CANCELLED&&info.error==ETIMEDOUT,
			"migration timeout retains its original terminal reason"
		);
	}
done:
	if(owner_started)task_join(owner,NULL);
	else if(owner)task_free(owner);
	__atomic_store_n(&probe.release,true,__ATOMIC_RELEASE);
	if(busy_started)task_join(busy,NULL);
	else if(busy)task_free(busy);
	if(probe.token)handoff_check(!sched_handoff_destroy(probe.token),"release the expired migration token");
	handoff_check(!task_bind_cpu(task_current(),previous),"restore the timeout observer's original binding");
}
