/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Invalid task reference releases must be refused without touching a task
 * that may already be freed, repeated release attempts must warn once, and
 * concurrent task_free() calls must let only one caller past the exchange.
 */
#define TAG "task-ref-warn"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<platform.h>

#define TASK_REF_WARN_RACE_ROUNDS 8

typedef struct task_ref_warn_capture{
	unsigned warnings;
}task_ref_warn_capture;

typedef struct task_ref_warn_race{
	task*target;
	volatile unsigned ready;
	volatile unsigned go;
	volatile unsigned done;
	volatile unsigned stop;
}task_ref_warn_race;

static int task_ref_warn_worker(void*context){
	(void)context;
	return 0;
}

static bool task_ref_warn_log(log_level level,const char*text,size_t length,
	void*data){
	task_ref_warn_capture*capture=data;
	(void)length;
	if(level==LOG_ALERT&&strstr(text,"task reference error"))
		capture->warnings++;
	return true;
}

static bool task_ref_warn_find_cpus(unsigned*cpus,unsigned count){
	unsigned found=0;
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map)&&found<count;i++){
		cpu*processor=cpus_virt_map[i];
		if(processor&&processor->status==CPU_RUNNING)cpus[found++]=i;
	}
	return found==count;
}

static int task_ref_warn_zero_test(task_ref_warn_capture*capture,bool free_task){
	task*t=NULL,*pin=NULL;
	char*name=NULL;
	task_state state;
	unsigned before;
	int result=EIO;
	t=task_create_kernel_ex("task-ref-warn-zero",task_ref_warn_worker,NULL,
		TASK_PRIORITY_DEFAULT,false);
	if(!t)return ENOMEM;
	pin=task_get(t);
	if(!pin)goto out;
	state=__atomic_load_n(&t->state,__ATOMIC_ACQUIRE);
	name=t->name;
	before=capture->warnings;
	t->name=(char*)(uintptr_t)1;
	__atomic_store_n(&t->refs,0,__ATOMIC_RELEASE);
	if(free_task)task_free(t);
	else task_put(t);
	if(free_task)task_free(t);
	else task_put(t);
	log_flush_sync();
	if(__atomic_load_n(&t->refs,__ATOMIC_ACQUIRE)==0&&
		__atomic_load_n(&t->state,__ATOMIC_ACQUIRE)==state&&
		capture->warnings==before+1)result=0;
	__atomic_store_n(&t->refs,2,__ATOMIC_RELEASE);
	t->name=name;
out:
	if(t)task_free(t);
	if(pin)task_put(pin);
	return result;
}

static int task_ref_warn_dead_test(task_ref_warn_capture*capture){
	task*t=NULL,*pin=NULL;
	task_state state;
	unsigned before;
	int refs,result=EIO;
	t=task_create_kernel_ex("task-ref-warn-dead",task_ref_warn_worker,NULL,
		TASK_PRIORITY_DEFAULT,false);
	if(!t)return ENOMEM;
	pin=task_get(t);
	if(!pin)goto out;
	task_free(t);
	log_flush_sync();
	before=capture->warnings;
	task_free(t);
	task_free(t);
	log_flush_sync();
	refs=__atomic_load_n(&t->refs,__ATOMIC_ACQUIRE);
	state=__atomic_load_n(&t->state,__ATOMIC_ACQUIRE);
	if(capture->warnings==before+1&&refs==1&&state==TASK_DEAD)result=0;
out:
	if(pin)task_put(pin);
	else if(t)task_free(t);
	return result;
}

static int task_ref_warn_race_worker(void*context){
	task_ref_warn_race*race=context;
	unsigned round=0;
	for(;;){
		__atomic_add_fetch(&race->ready,1,__ATOMIC_ACQ_REL);
		selftest_wait_while(__atomic_load_n(&race->go,__ATOMIC_ACQUIRE)<=round)
			cpu_relax();
		if(__atomic_load_n(&race->stop,__ATOMIC_ACQUIRE))break;
		task_free(race->target);
		__atomic_add_fetch(&race->done,1,__ATOMIC_ACQ_REL);
		round++;
	}
	return 0;
}

static int task_ref_warn_race_test(void){
	task_ref_warn_race race={0};
	task*target=NULL,*pin1=NULL,*pin2=NULL;
	task*workers[2]={NULL};
	unsigned cpus[2],started=0,pins;
	task_state state;
	int result=0,code,refs;
	if(!task_ref_warn_find_cpus(cpus,ARRAYLEN(cpus)))return ENOTSUP;
	for(unsigned i=0;i<ARRAYLEN(workers);i++){
		workers[i]=task_create_kernel_ex("task-ref-warn-race",
			task_ref_warn_race_worker,&race,TASK_PRIORITY_DEFAULT,false);
		if(!workers[i]||task_bind_cpu(workers[i],cpus[i])||
			task_start(workers[i]))break;
		started++;
	}
	if(started!=ARRAYLEN(workers)){
		result=EIO;
		goto out;
	}
	for(unsigned round=0;round<TASK_REF_WARN_RACE_ROUNDS;round++){
		target=task_create_kernel_ex("task-ref-warn-target",
			task_ref_warn_worker,NULL,TASK_PRIORITY_DEFAULT,false);
		if(!target){result=ENOMEM;break;}
		pin1=task_get(target);
		pin2=task_get(target);
		if(!pin1||!pin2||
			__atomic_load_n(&target->refs,__ATOMIC_ACQUIRE)!=3){
			result=EIO;
			break;
		}
		race.target=target;
		selftest_wait_while(__atomic_load_n(&race.ready,__ATOMIC_ACQUIRE)<
			2*(round+1))task_msleep(1);
		__atomic_store_n(&race.go,round+1,__ATOMIC_RELEASE);
		selftest_wait_while(__atomic_load_n(&race.done,__ATOMIC_ACQUIRE)<
			2*(round+1))task_msleep(1);
		refs=__atomic_load_n(&target->refs,__ATOMIC_ACQUIRE);
		state=__atomic_load_n(&target->state,__ATOMIC_ACQUIRE);
		if(refs!=2||state!=TASK_DEAD){
			log_error("concurrent task_free refs=%d state=%s",refs,
				task_state_to_str(state,"invalid"));
			result=EIO;
			break;
		}
		race.target=NULL;
		task_put(pin1);pin1=NULL;
		task_put(pin2);pin2=NULL;
		target=NULL;
	}
out:
	__atomic_store_n(&race.stop,1,__ATOMIC_RELEASE);
	__atomic_store_n(&race.go,TASK_REF_WARN_RACE_ROUNDS+1,__ATOMIC_RELEASE);
	for(unsigned i=0;i<started;i++){
		if(selftest_task_join(workers[i],&code)||code)result=EIO;
		workers[i]=NULL;
	}
	for(unsigned i=0;i<ARRAYLEN(workers);i++)
		if(workers[i])task_free(workers[i]);
	if(target){
		refs=__atomic_load_n(&target->refs,__ATOMIC_ACQUIRE);
		state=__atomic_load_n(&target->state,__ATOMIC_ACQUIRE);
		pins=(pin1?1U:0U)+(pin2?1U:0U);
		if(state==TASK_DEAD&&refs==(int)pins){
			if(pin1)task_put(pin1);
			if(pin2)task_put(pin2);
		}else if(state!=TASK_DEAD&&refs==(int)(pins+1U)){
			task_free(target);
			if(pin1)task_put(pin1);
			if(pin2)task_put(pin2);
		}
	}
	return result;
}

static int task_ref_warn_selftest(void){
	task_ref_warn_capture capture={0};
	log_backend*backend=NULL;
	unsigned cpus[2];
	int result,first=0;
	if(!task_ref_warn_find_cpus(cpus,ARRAYLEN(cpus)))return ENOTSUP;
	backend=log_register_flush_cb_no_replay("task-ref-warn",LOG_ALERT,
		task_ref_warn_log,&capture);
	if(!backend)return ENOMEM;
	result=task_ref_warn_zero_test(&capture,false);
	if(result&&!first)first=result;
	result=task_ref_warn_zero_test(&capture,true);
	if(result&&!first)first=result;
	result=task_ref_warn_dead_test(&capture);
	if(result&&!first)first=result;
	result=task_ref_warn_race_test();
	if(result&&!first)first=result;
	log_flush_sync();
	if(capture.warnings!=3&&!first)first=EIO;
	if(log_unregister_flush_cb(backend))return EIO;
	return first;
}

REGISTER_DRIVER_SELFTEST(task_ref_warn,"task-ref-warn",
	"invalid task reference releases warn once and are refused",
	task_ref_warn_selftest,SELFTEST_EXPLICIT|SELFTEST_ALLOW_ENOTSUP);
