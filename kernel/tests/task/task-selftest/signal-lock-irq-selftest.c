/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Both signal posting and the epoll_pwait mask store take signal_state's
 * lock while another cpu can hold sched_lock.  An IPI on the lock holder's
 * cpu must stay pending until the signal lock is dropped, or the two cpus
 * wait for each other forever.
 */
#define TAG "signal-lock-irq"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"../../../task/signal/signal-lock-test.h"
#include"../../../task/syscall_epoll/epoll-test.h"

#define SIGNAL_LOCK_TEST_SGI 7U
#define OWNER_PAUSE_MS 20
#define OWNER_RENDEZVOUS_MS 1000

typedef enum signal_lock_test_mode{
	SIGNAL_LOCK_TEST_SEND,
	SIGNAL_LOCK_TEST_EPOLL,
}signal_lock_test_mode;

#if defined(__aarch64__)
typedef struct signal_lock_race{
	signal_lock_test_mode mode;
	task*holder;
	signal_state*signals;
	unsigned owner_cpu;
	uint64_t saved;
	volatile unsigned entered;
	volatile unsigned sched_held;
	volatile unsigned sgi_sent;
	volatile unsigned irq_entries;
	volatile unsigned irq_done;
	volatile unsigned peer_result;
	volatile unsigned missed;
	volatile unsigned abort;
	volatile unsigned peer_ready;
}signal_lock_race;

static bool signal_lock_test_irq(unsigned irq,void*context){
	signal_lock_race*race=context;
	(void)irq;
	__atomic_add_fetch(&race->irq_entries,1,__ATOMIC_ACQ_REL);
	sched_lock_acquire();
	sched_lock_release();
	__atomic_add_fetch(&race->irq_done,1,__ATOMIC_ACQ_REL);
	return true;
}

static void signal_lock_pause(task*t,signal_state*s,void*context){
	signal_lock_race*race=context;
	uint64_t deadline;
	(void)t;
	if(s!=race->signals||task_current()!=race->holder)return;
	if(__atomic_exchange_n(&race->entered,1,__ATOMIC_ACQ_REL))return;
	/* Wait for the opposite lock order unless a deadlocked peer cannot set it. */
	deadline=timer_read_milliseconds()+OWNER_RENDEZVOUS_MS;
	while(!__atomic_load_n(&race->sgi_sent,__ATOMIC_ACQUIRE)&&
		timer_read_milliseconds()<deadline)cpu_relax();
	if(!__atomic_load_n(&race->sgi_sent,__ATOMIC_ACQUIRE))
		__atomic_store_n(&race->missed,1,__ATOMIC_RELEASE);
	deadline=timer_read_milliseconds()+OWNER_PAUSE_MS;
	while(timer_read_milliseconds()<deadline)cpu_relax();
}

static int signal_lock_owner(void*context){
	signal_lock_race*race=context;
	uint64_t mask=sigmask(SIGUSR1);
	irq_enable(SIGNAL_LOCK_TEST_SGI);
	if(race->mode==SIGNAL_LOCK_TEST_EPOLL){
		epoll_test_store_mask(race->signals,mask,&race->saved);
		return 0;
	}
	return signal_send(task_current(),SIGUSR1,SI_KERNEL,0);
}

static int signal_lock_peer(void*context){
	signal_lock_race*race=context;
	bool pending;
	__atomic_store_n(&race->peer_ready,1,__ATOMIC_RELEASE);
	selftest_wait_while(!__atomic_load_n(&race->entered,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&race->abort,__ATOMIC_ACQUIRE))
		cpu_relax();
	if(__atomic_load_n(&race->abort,__ATOMIC_ACQUIRE))return ECANCELED;
	sched_lock_acquire();
	__atomic_store_n(&race->sched_held,1,__ATOMIC_RELEASE);
	if(irq_send_ipi(SIGNAL_LOCK_TEST_SGI,ULL(1)<<race->owner_cpu))
		__atomic_store_n(&race->peer_result,EIO,__ATOMIC_RELEASE);
	__atomic_store_n(&race->sgi_sent,1,__ATOMIC_RELEASE);
	pending=signal_pending(race->holder);
	sched_lock_release();
	return pending?EIO:__atomic_load_n(&race->peer_result,__ATOMIC_ACQUIRE);
}

static bool signal_lock_find_cpus(unsigned*cpus,unsigned count){
	unsigned found=0;
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map)&&found<count;i++){
		cpu*processor=cpus_virt_map[i];
		if(processor&&processor->status==CPU_RUNNING)cpus[found++]=i;
	}
	return found==count;
}

static int signal_lock_race_run(signal_lock_test_mode mode){
	signal_lock_race race={.mode=mode};
	task*owner=NULL,*peer=NULL;
	unsigned cpus[3];
	unsigned owner_result=EIO,peer_result=EIO;
	int irq_result;
	int owner_code=0,peer_code=0;
	bool registered=false,owner_started=false,peer_started=false;
	bool owner_joined=false,peer_joined=false;
	if(!signal_lock_find_cpus(cpus,ARRAYLEN(cpus)))return ENOTSUP;
	race.owner_cpu=cpus[0];
	owner=task_create_kernel_ex("signal-lock-owner",signal_lock_owner,&race,
		TASK_PRIORITY_DEFAULT,false);
	peer=task_create_kernel_ex("signal-lock-peer",signal_lock_peer,&race,
		TASK_PRIORITY_DEFAULT,false);
	if(!owner||!peer){
		irq_result=ENOMEM;
		goto out;
	}
	owner->signals=signal_state_new();
	if(!owner->signals){
		irq_result=ENOMEM;
		goto out;
	}
	owner->signals->blocked=sigmask(SIGUSR1);
	race.holder=owner;
	race.signals=owner->signals;
	if(task_bind_cpu(owner,cpus[0])||task_bind_cpu(peer,cpus[1])){
		irq_result=EIO;
		goto out;
	}
	irq_result=irq_register(SIGNAL_LOCK_TEST_SGI,signal_lock_test_irq,&race,
		"signal-lock-irq-test");
	if(irq_result)goto out;
	registered=true;
	irq_enable(SIGNAL_LOCK_TEST_SGI);
	signal_lock_test_set_hook(signal_lock_pause,&race);
	if(task_start(peer)){
		irq_result=EIO;
		goto out;
	}
	peer_started=true;
	selftest_wait_while(!__atomic_load_n(&race.peer_ready,__ATOMIC_ACQUIRE))
		task_msleep(1);
	if(!__atomic_load_n(&race.peer_ready,__ATOMIC_ACQUIRE)){
		log_error("peer never started");
		irq_result=EIO;
		goto out;
	}
	if(task_start(owner)){
		irq_result=EIO;
		goto out;
	}
	owner_started=true;
	peer_result=selftest_task_join(peer,&peer_code);
	peer_joined=true;
	owner_result=selftest_task_join(owner,&owner_code);
	owner_joined=true;
	signal_lock_test_set_hook(NULL,NULL);
	if(peer_result||owner_result||peer_code||owner_code||
		!__atomic_load_n(&race.entered,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&race.sched_held,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&race.irq_done,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&race.missed,__ATOMIC_ACQUIRE)){
		log_error("mode=%u owner=%u/%d peer=%u/%d entered=%u held=%u irq=%u/%u missed=%u",
			mode,owner_result,owner_code,peer_result,peer_code,
			__atomic_load_n(&race.entered,__ATOMIC_ACQUIRE),
			__atomic_load_n(&race.sched_held,__ATOMIC_ACQUIRE),
			__atomic_load_n(&race.irq_entries,__ATOMIC_ACQUIRE),
			__atomic_load_n(&race.irq_done,__ATOMIC_ACQUIRE),
			__atomic_load_n(&race.missed,__ATOMIC_ACQUIRE));
		irq_result=EIO;
	}
out:
	__atomic_store_n(&race.abort,1,__ATOMIC_RELEASE);
	signal_lock_test_set_hook(NULL,NULL);
	if(peer_started&&!peer_joined){
		int code;
		if(selftest_task_join(peer,&code)||code)irq_result=EIO;
	}
	if(owner_started&&!owner_joined){
		int code;
		if(selftest_task_join(owner,&code)||code)irq_result=EIO;
	}
	if(peer&&!peer_started)task_free(peer);
	if(owner&&!owner_started)task_free(owner);
	if(registered){
		irq_disable(SIGNAL_LOCK_TEST_SGI);
		(void)irq_unregister_handler(SIGNAL_LOCK_TEST_SGI,
			signal_lock_test_irq,&race);
	}
	return irq_result;
}
#endif

static int signal_lock_send_selftest(void){
#if !defined(__aarch64__)
	return ENOTSUP;
#else
	return signal_lock_race_run(SIGNAL_LOCK_TEST_SEND);
#endif
}

static int epoll_mask_selftest(void){
#if !defined(__aarch64__)
	return ENOTSUP;
#else
	return signal_lock_race_run(SIGNAL_LOCK_TEST_EPOLL);
#endif
}

REGISTER_DRIVER_SELFTEST(signal_lock_irq,"signal-lock-irq",
	"signal posting locks against SMP interrupts",signal_lock_send_selftest,
	SELFTEST_DEFAULT|SELFTEST_ALLOW_ENOTSUP);
REGISTER_DRIVER_SELFTEST(epoll_mask_irq,"epoll-mask-irq",
	"epoll signal mask locks against SMP interrupts",epoll_mask_selftest,
	SELFTEST_DEFAULT|SELFTEST_ALLOW_ENOTSUP);
