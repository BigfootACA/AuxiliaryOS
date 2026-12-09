/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A task reference held across an interrupt must not reverse the scheduler
 * lock order.  The first phase pins one task in task_get() while another
 * holds sched_lock and sends an IPI: the handler asks for sched_lock after
 * the interrupted task took task_ref_lock with interrupts enabled.  The
 * second phase keeps references and pid lookups crossing on every CPU.
 */
#define TAG "task-ref-irq"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"../../../task/task-ref-test.h"

#define TASK_REF_TEST_SGI 6U
#define OWNER_PAUSE_MS 20
#define STRESS_WORKERS 4
#define STRESS_ROUNDS 512

typedef struct task_ref_race{
	task*owner;
	task*holder;
	unsigned owner_cpu;
	volatile unsigned entered;
	volatile unsigned sched_held;
	volatile unsigned sgi_sent;
	volatile unsigned irq_entries;
	volatile unsigned irq_done;
	volatile unsigned peer_result;
}task_ref_race;

typedef struct task_ref_stress{
	task*target;
	volatile unsigned errors;
}task_ref_stress;

#if defined(__aarch64__)
static bool task_ref_test_irq(unsigned irq,void*context){
	task_ref_race*race=context;
	(void)irq;
	__atomic_add_fetch(&race->irq_entries,1,__ATOMIC_ACQ_REL);
	sched_lock_acquire();
	sched_lock_release();
	__atomic_add_fetch(&race->irq_done,1,__ATOMIC_ACQ_REL);
	return true;
}

static void task_ref_pause(task*t,void*context){
	task_ref_race*race=context;
	uint64_t deadline;
	if(t!=race->owner||task_current()!=race->holder)return;
	if(__atomic_exchange_n(&race->entered,1,__ATOMIC_ACQ_REL))return;
	/* Wait for the opposite lock order unless a deadlocked peer cannot set it. */
	deadline=timer_read_milliseconds()+2*OWNER_PAUSE_MS;
	while(!__atomic_load_n(&race->sgi_sent,__ATOMIC_ACQUIRE)&&
		timer_read_milliseconds()<deadline)cpu_relax();
	deadline=timer_read_milliseconds()+OWNER_PAUSE_MS;
	while(timer_read_milliseconds()<deadline)cpu_relax();
}

static int task_ref_owner(void*context){
	task_ref_race*race=context;
	task*pin;
	irq_enable(TASK_REF_TEST_SGI);
	pin=task_get(race->owner);
	if(!pin)return EIO;
	task_put(pin);
	return 0;
}

static int task_ref_peer(void*context){
	task_ref_race*race=context;
	task*pin;
	selftest_wait_while(!__atomic_load_n(&race->entered,__ATOMIC_ACQUIRE))
		cpu_relax();
	sched_lock_acquire();
	__atomic_store_n(&race->sched_held,1,__ATOMIC_RELEASE);
	if(irq_send_ipi(TASK_REF_TEST_SGI,ULL(1)<<race->owner_cpu))
		__atomic_store_n(&race->peer_result,EIO,__ATOMIC_RELEASE);
	__atomic_store_n(&race->sgi_sent,1,__ATOMIC_RELEASE);
	pin=task_get(race->owner);
	sched_lock_release();
	if(!pin)return EIO;
	task_put(pin);
	return __atomic_load_n(&race->peer_result,__ATOMIC_ACQUIRE);
}

static int task_ref_stress_worker(void*context){
	task_ref_stress*stress=context;
	for(unsigned i=0;i<STRESS_ROUNDS;i++){
		task*t=(i&1)?task_get(stress->target):
			task_find_get(stress->target->pid);
		if(!t)__atomic_add_fetch(&stress->errors,1,__ATOMIC_RELAXED);
		else task_put(t);
		if(!(i&63))task_msleep(1);
	}
	return 0;
}

#endif
static bool task_ref_find_cpus(unsigned*cpus,unsigned count){
	unsigned found=0;
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map)&&found<count;i++){
		cpu*processor=cpus_virt_map[i];
		if(processor&&processor->status==CPU_RUNNING)cpus[found++]=i;
	}
	return found==count;
}

#if defined(__aarch64__)
static int task_ref_race_run(task*current){
	task_ref_race race={.owner=current};
	task*owner=NULL,*peer=NULL;
	unsigned cpus[3];
	unsigned owner_result=EIO,peer_result=EIO;
	int irq_result;
	bool registered=false,owner_started=false,peer_started=false;
	if(!task_ref_find_cpus(cpus,ARRAYLEN(cpus)))return ENOTSUP;
	race.owner_cpu=cpus[0];
	irq_result=irq_register(TASK_REF_TEST_SGI,task_ref_test_irq,&race,
		"task-ref-irq-test");
	if(irq_result)return irq_result;
	registered=true;
	irq_enable(TASK_REF_TEST_SGI);
	owner=task_create_kernel_ex("task-ref-owner",task_ref_owner,&race,
		TASK_PRIORITY_DEFAULT,false);
	peer=task_create_kernel_ex("task-ref-peer",task_ref_peer,&race,
		TASK_PRIORITY_DEFAULT,false);
	race.holder=owner;
	if(!owner||!peer||task_bind_cpu(owner,cpus[0])||
		task_bind_cpu(peer,cpus[1])){
		irq_result=EIO;
		goto out;
	}
	task_ref_test_set_hook(task_ref_pause,&race);
	if(task_start(peer)){
		irq_result=EIO;
		goto out;
	}
	peer_started=true;
	if(task_start(owner)){
		irq_result=EIO;
		goto out;
	}
	owner_started=true;
	peer_result=selftest_task_join(peer,NULL);
	owner_result=selftest_task_join(owner,NULL);
	task_ref_test_set_hook(NULL,NULL);
	if(peer_result||owner_result||
		!__atomic_load_n(&race.entered,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&race.sched_held,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&race.irq_done,__ATOMIC_ACQUIRE)){
		log_error("owner=%u peer=%u entered=%u held=%u irq=%u/%u",
			owner_result,peer_result,
			__atomic_load_n(&race.entered,__ATOMIC_ACQUIRE),
			__atomic_load_n(&race.sched_held,__ATOMIC_ACQUIRE),
			__atomic_load_n(&race.irq_entries,__ATOMIC_ACQUIRE),
			__atomic_load_n(&race.irq_done,__ATOMIC_ACQUIRE));
		irq_result=EIO;
	}
out:
	task_ref_test_set_hook(NULL,NULL);
	if(peer&&!peer_started)task_free(peer);
	if(owner&&!owner_started)task_free(owner);
	if(registered){
		irq_disable(TASK_REF_TEST_SGI);
		(void)irq_unregister_handler(TASK_REF_TEST_SGI,
			task_ref_test_irq,&race);
	}
	return irq_result;
}

static int task_ref_stress_run(task*current){
	task_ref_stress stress={.target=current};
	task*workers[STRESS_WORKERS]={0};
	unsigned started=0,cpus[STRESS_WORKERS];
	int result=0,code;
	if(!task_ref_find_cpus(cpus,ARRAYLEN(cpus)))return ENOTSUP;
	for(unsigned i=0;i<ARRAYLEN(workers);i++){
		workers[i]=task_create_kernel_ex("task-ref-stress",
			task_ref_stress_worker,&stress,TASK_PRIORITY_DEFAULT,false);
		if(!workers[i]||task_bind_cpu(workers[i],cpus[i])||
			task_start(workers[i]))break;
		started++;
	}
	for(unsigned i=0;i<started;i++)
		if(selftest_task_join(workers[i],&code)||code)result=EIO;
	for(unsigned i=started;i<ARRAYLEN(workers);i++)
		if(workers[i])task_free(workers[i]);
	if(__atomic_load_n(&stress.errors,__ATOMIC_ACQUIRE))result=EIO;
	return result;
}
#endif

typedef struct task_ref_final_check{
	task*target;
	unsigned calls;
}task_ref_final_check;

static int task_ref_final_entry(void*context){
	(void)context;
	return 0;
}

static void task_ref_final_hook(task*t,void*context){
	task_ref_final_check*check=context;
	if(t==check->target)__atomic_add_fetch(&check->calls,1,__ATOMIC_RELAXED);
}

static int task_ref_final_put_test(void){
	task*t=task_create_kernel_ex("task-ref-final",task_ref_final_entry,NULL,
		TASK_PRIORITY_DEFAULT,false);
	if(!t)return ENOMEM;
	task_ref_final_check check={.target=t};
	task_ref_test_set_hook(task_ref_final_hook,&check);
	task_put(t);
	task_ref_test_set_hook(NULL,NULL);
	if(__atomic_load_n(&check.calls,__ATOMIC_RELAXED)){
		log_error("final reference still notified the test hook");
		return EIO;
	}
	return 0;
}

typedef struct task_ref_sync_check{
	task*current;
	task*holder;
	volatile unsigned entered;
	volatile unsigned active;
}task_ref_sync_check;

static void task_ref_sync_hook(task*t,void*context){
	task_ref_sync_check*check=context;
	uint64_t deadline;
	if(t!=check->current||task_current()!=check->holder)return;
	__atomic_add_fetch(&check->active,1,__ATOMIC_RELAXED);
	__atomic_store_n(&check->entered,1,__ATOMIC_RELEASE);
	deadline=timer_read_milliseconds()+100;
	while(timer_read_milliseconds()<deadline)cpu_relax();
	__atomic_sub_fetch(&check->active,1,__ATOMIC_RELAXED);
}

static int task_ref_sync_worker(void*context){
	task_ref_sync_check*check=context;
	task*pin=task_get(check->current);
	if(!pin)return EIO;
	task_put(pin);
	return 0;
}

static int task_ref_hook_sync_test(task*current){
	task_ref_sync_check check={.current=current};
	task*worker=NULL;
	unsigned cpus[2];
	uint64_t deadline;
	int result=0,code=EIO;
	if(!task_ref_find_cpus(cpus,ARRAYLEN(cpus)))return ENOTSUP;
	worker=task_create_kernel_ex("task-ref-sync",task_ref_sync_worker,&check,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_bind_cpu(worker,cpus[1]))goto out;
	check.holder=worker;
	task_ref_test_set_hook(task_ref_sync_hook,&check);
	if(task_start(worker))goto out;
	deadline=timer_read_milliseconds()+1000;
	while(!__atomic_load_n(&check.entered,__ATOMIC_ACQUIRE)&&
		timer_read_milliseconds()<deadline)task_msleep(1);
	if(!__atomic_load_n(&check.entered,__ATOMIC_ACQUIRE)){
		log_error("hook sync worker did not enter before the deadline");
		result=EIO;
		goto join;
	}
	task_ref_test_set_hook(NULL,NULL);
	if(__atomic_load_n(&check.active,__ATOMIC_ACQUIRE)){
		log_error("hook replacement returned while the old callback was active");
		result=EIO;
	}
join:
	if(selftest_task_join(worker,&code)||code)result=EIO;
	worker=NULL;
out:
	task_ref_test_set_hook(NULL,NULL);
	if(worker)task_free(worker);
	return result;
}

typedef struct task_ref_hook_check{
	task*current;
	unsigned seen,locked;
}task_ref_hook_check;

static void task_ref_check_context(task*t,void*context){
	task_ref_hook_check*check=context;

	if(t!=check->current||task_current()!=check->current)return;
	__atomic_add_fetch(&check->seen,1,__ATOMIC_RELAXED);
	if(task_ref_test_lock_held())
		__atomic_add_fetch(&check->locked,1,__ATOMIC_RELAXED);
}

static int task_ref_test_hook_context(task*current){
	task_ref_hook_check check={.current=current};
	int score,read,write=EIO;
	task*pin;

	if(!sched_can_block())return EIO;
	task_ref_test_set_hook(task_ref_check_context,&check);
	pin=task_get(current);
	read=task_get_oom_score_adj(current,&score);
	if(!read)write=task_set_oom_score_adj(current,score);
	if(pin)task_put(pin);
	task_ref_test_set_hook(NULL,NULL);
	if(!pin||read||write||check.seen!=4||check.locked){
		log_error("reference notifications: seen=%u atomic=%u",
			check.seen,check.locked);
		return EIO;
	}
	return 0;
}

static int task_ref_irq_selftest(void){
	task*current=task_current();
	int result,first=0;

	if(!current)return ESRCH;
	result=task_ref_final_put_test();
	if(result&&!first)first=result;
	result=task_ref_hook_sync_test(current);
	if(result&&result!=ENOTSUP&&!first)first=result;
	result=task_ref_test_hook_context(current);
	if(result&&!first)first=result;
	if(first)return first;
#if !defined(__aarch64__)
	return ENOTSUP;
#else
	result=task_ref_race_run(current);
	if(result==ENOTSUP)return 0;
	if(result)return result;
	result=task_ref_stress_run(current);
	return result==ENOTSUP?0:result;
#endif
}

REGISTER_SELFTEST(task_ref_irq,"task-ref-irq","sched_selftest",
	"task reference locking under SMP interrupts",task_ref_irq_selftest,
	SELFTEST_DEFAULT|SELFTEST_ALLOW_ENOTSUP);
