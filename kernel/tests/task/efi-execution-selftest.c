/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-execution-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<context.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/task/exec.h>
#include<kernel/mm/vma.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/task/handoff.h>
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/execution/service-trace.h"
#include"../../uefi/execution/service-delay.h"
#include<platform.h>
#include<irqflags.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void execute(const char*path,int wanted_code,uint64_t wanted_status){
	task*child=user_task_create("efi-test",path),*pin;
	int code=-1;
	check(child!=NULL,"create an EFI user task through the common exec entry");
	if(!child)return;
	pin=task_get(child);
	if(task_start(child)){
		check(false,"start an EFI user task");
		task_free(child);
		task_put(pin);
		return;
	}
	check(!task_join_handoff(child,&code)&&code==wanted_code,"EFI execution produces the expected process exit code");
	check(pin->image_status==wanted_status,"preserve the complete 64-bit EFI return status");
	task_put(pin);
}

static void release_domain(void*data){
	efi_domain_unref(data);
}

static void execute_explicit(efi_domain*domain,const char*path,int wanted_code,uint64_t wanted_status){
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args(
		"efi-test-authorized",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain
	),*pin;
	int code=-1;
	check(child!=NULL,"create an authorized explicit EFI boot entry");
	if(!child)return;
	pin=task_get(child);
	if(task_start(child)){
		check(false,"start an authorized explicit EFI boot entry");
		task_free(child);
		task_put(pin);
		return;
	}
	check(!task_join_handoff(child,&code)&&code==wanted_code,"authorized EFI boot entry produces the expected exit code");
	check(pin->image_status==wanted_status,"authorized EFI boot entry preserves the complete return status");
	task_put(pin);
}

static int destroyed;

static void destroy_prepared(efi_domain*domain){
	domain->test_prepare_hook=NULL;
	destroyed=efi_domain_destroy(domain);
}

static void execute_destroyed(void){
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	check(domain!=NULL,"create a Runtime to destroy");
	if(!domain)return;
	domain->test_prepare_hook=destroy_prepared;
	execute_explicit(domain,"/efi/error.efi",1,EFI_OUT_OF_RESOURCES);
	check(destroyed==EBUSY,"an image being prepared prevents the destruction of its Runtime");
	check(!efi_domain_destroy(domain),"which succeeds once the image is gone");
	efi_domain_unref(domain);
}

static void execute_noalloc_exit_probe(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	if(!domain){
		check(false,"create a fresh Runtime without a retained binding");
		return;
	}
	int error=efi_execution_tables_create(domain);
	check(!error,"prepare the fresh Runtime tables");
	if(error){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
		return;
	}
	execute_explicit(domain,"/efi/boot-exit-probe.efi",0,EFI_SUCCESS);
#if defined(HAVE_cpu_context_aarch64)
	efi_domain_info info={0};
	efi_service_trace_record last={0};
	check(
		!efi_domain_query(domain,&info)&&!efi_service_trace_latest_handoff(&last)&&last.domain==info.id&&
		last.phase==EFI_SERVICE_TRACE_HANDOFF&&last.handoff_stage==EFI_HANDOFF_TRACE_REQUEST_MAP&&
		last.handoff_status==EFI_INVALID_PARAMETER&&last.timestamp&&!last.memory_map_key,
		"real timestamped direct-EBS failure survives EFI service polling"
	);
#endif
	check(!efi_domain_destroy(domain),"destroy the direct-EBS test Runtime");
	efi_domain_unref(domain);
}

static void execute_from_shell(void){
	char*argv[]={"/bin/sh","-c","/efi/HelloWorld.efi && /efi/probe.efi",NULL};
	char*envp[]={"PATH=/bin","TERM=linux",NULL};
	task*child=user_task_create_args("efi-shell","/bin/sh",argv,envp);
	int code=-1;
	check(child!=NULL,"create an ELF shell for native EFI execve");
	if(!child)return;
	if(task_start(child)){
		check(false,"start the ELF shell for native EFI execve");
		task_free(child);
		return;
	}
	check(!task_join(child,&code)&&code==0,"the userspace shell directly executes native EFI applications");
}

static int stall_peer(void*context){
	bool*stop=context;
	while(!__atomic_load_n(stop,__ATOMIC_ACQUIRE))task_yield();
	return 0;
}

static void zero_stall(efi_domain*domain){
	task*owner=task_current();
	int binding=-1,code=-1;
	bool stop=false;
	if(task_get_cpu_binding(owner,&binding)||task_bind_cpu(owner,0)){
		check(false,"bind the zero Stall caller");
		return;
	}
	task_yield();
	task*peer=task_create_kernel_ex("efi-stall-peer",stall_peer,&stop,owner->priority,false);
	if(!peer||task_bind_cpu(peer,0)||task_start(peer)){
		check(false,"start a runnable peer on the zero Stall caller's CPU");
		if(peer)task_free(peer);
		(void)task_bind_cpu(owner,binding);
		return;
	}
	/* Mask timer preemption so only an explicit yield can switch callers. */
	uintn_t flags=arch_local_irq_save();
	uint64_t switches=owner->switches;
	bool success=true;
	for(unsigned i=0;i<32;i++)success&=efi_service_stall(domain,owner,0)==EFI_SUCCESS;
	uint64_t switched=owner->switches-switches;
	arch_local_irq_restore(flags);
	__atomic_store_n(&stop,true,__ATOMIC_RELEASE);
	log_info("EFI zero Stall context switches: %llu",(unsigned long long)switched);
	check(success,"zero Stall calls succeed with a runnable peer");
	check(!switched,"zero Stall does not surrender a timeslice to a runnable peer");
	check(!task_join(peer,&code)&&!code,"join the zero Stall peer");
	check(!task_bind_cpu(owner,binding),"restore the zero Stall caller's CPU binding");
}

static int efi_execution_selftest(void){
	efi_domain*domain,*replacement;
	efi_domain_info before={0},after={0};
	task*held=NULL;
	passed=failed=0;
	file*fixture=NULL;
	if(file_open(NULL,&fixture,"/efi/probe.efi",FILE_ROX)!=0)return ENODEV;
	file_unref(fixture);
	domain=efi_domain_default_get();
	if(!domain)return ENOMEM;
	execute("/efi/probe.efi",0,EFI_SUCCESS);
	uint64_t started=timer_read_milliseconds();
	execute_noalloc_exit_probe();
	log_debug("EFI boot exit validation probe elapsed: %llums",
		(unsigned long long)(timer_read_milliseconds()-started));
	zero_stall(domain);
	execute("/efi/runtime.efi",0,EFI_SUCCESS);
	execute("/efi/HelloWorld.efi",0,EFI_SUCCESS);
	execute_from_shell();
	check(!efi_domain_query(domain,&before),"query the populated default Runtime");
	for(unsigned i=0;i<3;i++)execute("/efi/probe.efi",0,EFI_SUCCESS);
	execute("/efi/error.efi",1,EFI_OUT_OF_RESOURCES);
	execute_destroyed();
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after),
		"normal image return releases code, metadata and private stacks"
	);
	held=user_task_create("efi-held","/efi/hold.efi");
	if(held&&task_start(held)){
		task_free(held);
		held=NULL;
	}
	check(held!=NULL,"start a second live image in the Runtime");
	if(held){
		bool attached=false;
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when attached",__FILE__,__LINE__);
			do{
				sched_lock_acquire();
				attached=held->exec_binding!=NULL;
				sched_lock_release();
				if(attached)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(attached,"the second image entered its EFI execution binding");
		mm_struct*mm=efi_domain_mm_get(domain);
		check(mm&&held->mm==mm,"concurrent EFI applications share the Runtime page table");
		mm_unref(mm);
		check(efi_domain_destroy(domain)==EBUSY,"an active execution prevents unsafe Runtime destruction");
	}
	execute("/efi/fault.efi",128+11,0);
	if(held){
		int code=-1;
		check(!task_join(held,&code)&&code==128+9,"an image fault terminates every live member of the Runtime");
	}
	check(!efi_domain_query(domain,&after)&&after.state==EFI_DOMAIN_DEAD,"an unrecoverable image fault terminates its Runtime");
	replacement=efi_domain_default_get();
	check(replacement&&replacement!=domain,"rebuild the default Runtime after an EFI fault");
	if(replacement){
		check(!efi_domain_query(replacement,&after)&&after.generation==before.generation+1,"fault reconstruction advances the default generation");
		execute("/efi/probe.efi",0,EFI_SUCCESS);
		efi_domain_unref(replacement);
	}
	efi_domain_unref(domain);
	log_info("EFI execution self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_execution,"efi-execution","native EFI execution self test",efi_execution_selftest,SELFTEST_ALLOW_ENODEV);
