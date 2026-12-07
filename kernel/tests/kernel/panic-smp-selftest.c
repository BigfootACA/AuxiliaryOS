/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/panic.h>
#include<kernel/core/reboot.h>
#include<kernel/soc/watchdog.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/tests/selftest.h>
#include<platform.h>

static unsigned panic_test_peers;
static bool panic_test_abort;
static unsigned panic_test_ready,panic_test_arrived,panic_test_notified;
static bool panic_test_concurrent,panic_test_watchdog;
static bool panic_test_immediate;
static uint64_t panic_test_ticks[ARRAYLEN(cpus_virt_map)];
static uint64_t panic_test_snapshot[ARRAYLEN(cpus_virt_map)];

static void panic_test_early_cmdline(cmdline_argument*argument){
	if(!argument||!argument->value.boolean)return;
	log_info("PANIC-ARMED: early persistence panic test");
	panic("deliberate early persistence panic test");
}

REGISTER_EARLY_CMDLINE(panic_test_early){
	.key="panic_test_early",
	.type=cmd_cb_bool,
	.target.boolean=NULL,
	.callback.func=panic_test_early_cmdline,
	.val_len=sizeof(bool),
};

static int panic_test_heartbeat(void*data){
	unsigned index=(unsigned)(uintn_t)data;
	while(!__atomic_load_n(&panic_test_abort,__ATOMIC_ACQUIRE)){
		uint64_t ticks=__atomic_add_fetch(&panic_test_ticks[index],1,__ATOMIC_RELAXED);
		if(!(ticks&1023U))task_yield();
		cpu_relax();
	}
	return 0;
}

static int panic_test_start_heartbeat(unsigned index){
	task*worker=task_create_kernel_ex("panic-smp-peer",panic_test_heartbeat,
		(void*)(uintn_t)index,TASK_PRIORITY_DEFAULT,true);
	int r;
	if(!worker)return errno?:ENOMEM;
	if((r=task_bind_cpu(worker,(int)index))==0)r=task_start(worker);
	if(r)task_free(worker);
	return r;
}

static void panic_test_reboot(kern_reboot_notify_data*data){
	(void)data;
	for(unsigned i=0;i<ARRAYLEN(panic_test_ticks);i++)
		if(__atomic_load_n(&panic_test_ticks[i],__ATOMIC_ACQUIRE)!=panic_test_snapshot[i]){
			log_error("panic-smp-test: peer %u ran during the reboot delay",i);
			return;
		}
	log_debug("panic-smp-test: peers stayed halted through the reboot delay");
}

static void panic_test_notify(void*data,unsigned event){
	unsigned stopped=0;
	cpu*self=cpu_get_current();
	(void)data;
	if(event!=KERN_PANIC_EVENT_PANICKED)return;
	if(__atomic_add_fetch(&panic_test_notified,1,__ATOMIC_RELAXED)!=1)
		log_error("panic-smp-test: more than one panic owner");
	if(panic_test_concurrent&&__atomic_load_n(&panic_test_arrived,__ATOMIC_ACQUIRE)!=2)
		log_error("panic-smp-test: concurrent panic barrier was not reached");
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		panic_test_snapshot[i]=__atomic_load_n(&panic_test_ticks[i],__ATOMIC_ACQUIRE);
		if(c&&c!=self&&panic_test_snapshot[i]&&
			__atomic_load_n(&c->status,__ATOMIC_ACQUIRE)==CPU_STOPPED)
			stopped++;
	}
	if(stopped==panic_test_peers)
		log_debug("panic-smp-test: %u peers halted before panic diagnostics",stopped);
	else log_error("panic-smp-test: only %u/%u peers halted",stopped,panic_test_peers);
}

static int panic_test_pretimeout(void*data){
	(void)data;
	unsigned running=0;
	cpu*self=cpu_get_current();
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(c&&c!=self&&c->status==CPU_RUNNING&&
			__atomic_load_n(&panic_test_ticks[i],__ATOMIC_ACQUIRE))running++;
	}
	log_debug("panic-smp-test: watchdog pretimeout with %u peers running",running);
	panic_advance(1,true,"deliberate watchdog pretimeout panic test");
	return 0;
}

static watchdog_pretimeout panic_test_diagnostic={.dump=panic_test_pretimeout};

static int panic_test_worker(void*data){
	(void)data;
	if(!panic_test_immediate)task_msleep(10000);
	if(__atomic_load_n(&panic_test_abort,__ATOMIC_ACQUIRE))return ECANCELED;
	if(panic_test_watchdog)return watchdog_pretimeout_notify();
	if(panic_test_concurrent){
		__atomic_add_fetch(&panic_test_ready,1,__ATOMIC_ACQ_REL);
		while(__atomic_load_n(&panic_test_ready,__ATOMIC_ACQUIRE)!=2){
			if(__atomic_load_n(&panic_test_abort,__ATOMIC_ACQUIRE))return ECANCELED;
			task_yield();
		}
		cpu_disable_interrupt();
		__atomic_add_fetch(&panic_test_arrived,1,__ATOMIC_ACQ_REL);
		while(__atomic_load_n(&panic_test_arrived,__ATOMIC_ACQUIRE)!=2)cpu_relax();
		panic("deliberate concurrent SMP panic test");
	}
	panic("deliberate SMP panic test");
	return 0;
}

static int panic_test_start(void){
	task*workers[2]={0};
	unsigned count=panic_test_concurrent?2U:1U;
	bool diagnostic_registered=false;
	int r;
	panic_test_peers=0;
	panic_test_abort=false;
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(c&&c->status==CPU_RUNNING){
			if((r=panic_test_start_heartbeat(i))!=0)goto stop;
			if(c->index)panic_test_peers++;
		}
	}
	if(!panic_test_peers&&!panic_test_immediate){r=ENOTSUP;goto stop;}
	for(unsigned i=0;i<count;i++){
		workers[i]=task_create_kernel_ex("panic-smp-test",panic_test_worker,
			NULL,TASK_PRIORITY_DEFAULT,true);
		if(!workers[i]){r=errno?:ENOMEM;goto free;}
		if((r=task_bind_cpu(workers[i],(int)i))!=0)goto free;
	}
	if((r=kern_panic_notify_register(panic_test_notify,NULL))!=0)goto free;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_EARLY,panic_test_reboot,NULL))!=0){
		(void)kern_panic_notify_unregister(panic_test_notify,NULL);
		goto free;
	}
	if(panic_test_watchdog){
		if((r=watchdog_pretimeout_register(&panic_test_diagnostic))!=0)goto unregister;
		diagnostic_registered=true;
	}
	for(unsigned i=0;i<count;i++){
		if((r=task_start(workers[i]))!=0)goto unregister;
		workers[i]=NULL;
	}
	log_debug("panic-smp-test: armed with %u peer CPUs",panic_test_peers);
	return 0;
unregister:
	__atomic_store_n(&panic_test_abort,true,__ATOMIC_RELEASE);
	if(diagnostic_registered)(void)watchdog_pretimeout_unregister(&panic_test_diagnostic);
	(void)kern_panic_notify_unregister(panic_test_notify,NULL);
	(void)kern_reboot_notify_unregister(REBOOT_PRIO_EARLY,panic_test_reboot,NULL);
free:
	for(unsigned i=0;i<count;i++)if(workers[i])task_free(workers[i]);
stop:
	__atomic_store_n(&panic_test_abort,true,__ATOMIC_RELEASE);
	return r;
}

static int panic_smp_selftest(void){
	return panic_test_start();
}

static int panic_concurrent_selftest(void){
	panic_test_concurrent=true;
	return panic_test_start();
}

static int panic_watchdog_selftest(void){
	panic_test_watchdog=true;
	return panic_test_start();
}

static int panic_immediate_selftest(void){
	panic_test_immediate=true;
	/* Let the delayed logfs probe establish its backend before panicking. */
	task_msleep(500);
	log_info("PANIC-ARMED: deliberate immediate persistence panic test");
	panic("deliberate immediate persistence panic test");
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	panic_smp,"panic-smp","stop peer CPUs before the panic delay",
	panic_smp_selftest,SELFTEST_EXPLICIT
);
REGISTER_DRIVER_SELFTEST(
	panic_concurrent,"panic-concurrent","concurrent panic owner and peer acknowledgement",
	panic_concurrent_selftest,SELFTEST_EXPLICIT
);
REGISTER_DRIVER_SELFTEST(
	panic_watchdog,"panic-watchdog","watchdog pretimeout panic stops running peers",
	panic_watchdog_selftest,SELFTEST_EXPLICIT
);
REGISTER_DRIVER_SELFTEST(
	panic_immediate,"panic-immediate","panic after delayed persistence probing",
	panic_immediate_selftest,SELFTEST_EXPLICIT
);
