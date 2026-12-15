/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "runtime-snapshot"

#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>
#include <kernel/task/sync.h>
#include <kernel/soc/cpu.h>
#include <platform.h>

#define RUNTIME_SNAPSHOT_SAMPLERS 3U
#define RUNTIME_SNAPSHOT_CYCLES 60U
#define RUNTIME_SNAPSHOT_SLEEP_MS 20U
#define RUNTIME_SNAPSHOT_SPIN 20000U
#define RUNTIME_SNAPSHOT_SLACK_MS 5U

struct runtime_snapshot_fixture;

struct runtime_snapshot_sampler{
	struct runtime_snapshot_fixture*fixture;
	unsigned index;
	volatile bool started;
	volatile bool done;
	bool ok;
	unsigned failures;
	uint64_t samples;
	uint64_t last_runtime,last_group_runtime,last_user,last_system;
	uint64_t last_info_runtime;
	uint64_t last_wall_start;
	uint64_t max_runtime;
};

struct runtime_snapshot_fixture{
	task*worker;
	pid_t tgid;
	volatile bool worker_started;
	volatile bool worker_done;
	volatile bool stop;
	struct runtime_snapshot_sampler samplers[RUNTIME_SNAPSHOT_SAMPLERS];
};

static void runtime_snapshot_fail(
	struct runtime_snapshot_sampler*s,const char*what
){
	if(!s->failures)
		log_error("FAIL: task runtime snapshot sampler %u saw %s",s->index,what);
	s->failures++;
}

static int runtime_snapshot_worker(void*arg){
	struct runtime_snapshot_fixture*f=arg;
	__atomic_store_n(&f->worker_started,true,__ATOMIC_RELEASE);
	for(unsigned cycle=0;cycle<RUNTIME_SNAPSHOT_CYCLES;cycle++){
		for(volatile unsigned i=0;i<RUNTIME_SNAPSHOT_SPIN;i++)cpu_relax();
		task_msleep(RUNTIME_SNAPSHOT_SLEEP_MS);
	}
	__atomic_store_n(&f->worker_done,true,__ATOMIC_RELEASE);
	return 0;
}

static int runtime_snapshot_sampler(void*arg){
	struct runtime_snapshot_sampler*s=arg;
	struct runtime_snapshot_fixture*f=s->fixture;
	task_info_snapshot info;
	uint64_t wall_start,wall_end,runtime,group,user,system,info_runtime=0;
	uint64_t last_wall_start=0,elapsed,delta;
	bool have_last=false,have_info=false;
	__atomic_store_n(&s->started,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&f->stop,__ATOMIC_ACQUIRE)){
		bool info_ok;
		wall_start=timer_read_milliseconds();
		runtime=task_runtime_milliseconds(f->worker);
		group=task_group_runtime_milliseconds(f->tgid);
		user=system=0;
		task_group_cputime_milliseconds(f->worker,&user,&system);
		info_ok=task_info_get_task(f->worker,&info)==0;
		if(info_ok)info_runtime=info.runtime_ms;
		wall_end=timer_read_milliseconds();
		if(have_last){
			elapsed=wall_end>=last_wall_start?wall_end-last_wall_start:0;
			if(runtime<s->last_runtime)
				runtime_snapshot_fail(s,"task runtime going backwards");
			if(group<s->last_group_runtime)
				runtime_snapshot_fail(s,"group runtime going backwards");
			if(user<s->last_user)
				runtime_snapshot_fail(s,"group user time going backwards");
			if(system<s->last_system)
				runtime_snapshot_fail(s,"group system time going backwards");
			if(have_info&&info_ok&&info_runtime<s->last_info_runtime)
				runtime_snapshot_fail(s,"task info runtime going backwards");
			delta=runtime>s->last_runtime?runtime-s->last_runtime:0;
			if(delta>elapsed+RUNTIME_SNAPSHOT_SLACK_MS)
				runtime_snapshot_fail(s,"task runtime counting off-CPU time");
			delta=group>s->last_group_runtime?group-s->last_group_runtime:0;
			if(delta>elapsed+RUNTIME_SNAPSHOT_SLACK_MS)
				runtime_snapshot_fail(s,"group runtime counting off-CPU time");
			delta=(user>s->last_user?user-s->last_user:0)+
				(system>s->last_system?system-s->last_system:0);
			if(delta>elapsed+RUNTIME_SNAPSHOT_SLACK_MS)
				runtime_snapshot_fail(s,"group cputime counting off-CPU time");
		}
		if(info_ok&&info.utime_ms+info.stime_ms>info.runtime_ms+2)
			runtime_snapshot_fail(s,"task info cputime exceeding runtime");
		if(runtime>s->max_runtime)s->max_runtime=runtime;
		s->last_runtime=runtime;
		s->last_group_runtime=group;
		s->last_user=user;
		s->last_system=system;
		if(info_ok){
			s->last_info_runtime=info_runtime;
			have_info=true;
		}
		last_wall_start=wall_start;
		have_last=true;
		s->samples++;
	}
	s->ok=!s->failures;
	__atomic_store_n(&s->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int runtime_snapshot_selftest(void){
	struct runtime_snapshot_fixture fixture={0};
	task*worker=NULL,*samplers[RUNTIME_SNAPSHOT_SAMPLERS]={0};
	cpu*worker_cpu=NULL,*sampler_cpus[RUNTIME_SNAPSHOT_SAMPLERS]={0};
	unsigned sampler_count=0,started_samplers=0;
	bool worker_started=false;
	int failed=0;
	cpumask_t affinity;
	uint64_t wall_start,wall_end,wall_elapsed;
	uint64_t final_runtime,final_group,final_user,final_system;
	for(unsigned i=0;i<CPU_MAX_COUNT;i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING)continue;
		if(!worker_cpu)worker_cpu=c;
		else if(sampler_count<RUNTIME_SNAPSHOT_SAMPLERS)
			sampler_cpus[sampler_count++]=c;
	}
	if(!worker_cpu||!sampler_count){
		log_info("task runtime snapshot self test skipped: needs two online CPUs");
		return 0;
	}
	if(!timer_read_freq()){
		log_info("task runtime snapshot self test skipped: no clocksource");
		return 0;
	}
	worker=task_create_kernel_ex(
		"runtime-target",runtime_snapshot_worker,&fixture,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!worker){
		log_error("FAIL: cannot create the runtime snapshot target");
		return ENOMEM;
	}
	fixture.worker=worker;
	fixture.tgid=worker->tgid;
	cpumask_zero(&affinity);
	cpumask_set(&affinity,worker_cpu->index);
	if(sched_task_set_affinity(worker,&affinity)){
		log_error("FAIL: cannot pin the runtime snapshot target");
		task_free(worker);
		return EIO;
	}
	for(unsigned i=0;i<sampler_count;i++){
		fixture.samplers[i].fixture=&fixture;
		fixture.samplers[i].index=i;
		samplers[i]=task_create_kernel_ex(
			"runtime-sampler",runtime_snapshot_sampler,
			&fixture.samplers[i],TASK_PRIORITY_DEFAULT,false
		);
		if(!samplers[i]){
			log_error("FAIL: cannot create a runtime snapshot sampler");
			failed=ENOMEM;
			goto out;
		}
		cpumask_zero(&affinity);
		cpumask_set(&affinity,sampler_cpus[i]->index);
		if(sched_task_set_affinity(samplers[i],&affinity)){
			log_error("FAIL: cannot pin a runtime snapshot sampler");
			failed=EIO;
			goto out;
		}
	}
	for(unsigned i=0;i<sampler_count;i++){
		if(task_start(samplers[i])){
			log_error("FAIL: cannot start a runtime snapshot sampler");
			failed=EIO;
			goto out;
		}
		started_samplers++;
	}
	for(unsigned i=0;i<started_samplers;i++)
		selftest_wait_while(!__atomic_load_n(
			&fixture.samplers[i].started,__ATOMIC_ACQUIRE
		))task_yield();
	wall_start=timer_read_milliseconds();
	if(task_start(worker)){
		log_error("FAIL: cannot start the runtime snapshot target");
		failed=EIO;
		goto out;
	}
	worker_started=true;
	selftest_wait_while(!__atomic_load_n(
		&fixture.worker_done,__ATOMIC_ACQUIRE
	))task_msleep(1);
	__atomic_store_n(&fixture.stop,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<started_samplers;i++){
		if(task_join(samplers[i],NULL))failed++;
		samplers[i]=NULL;
		if(!fixture.samplers[i].ok||!fixture.samplers[i].samples)failed++;
	}
	wall_end=timer_read_milliseconds();
	final_runtime=task_runtime_milliseconds(worker);
	final_group=task_group_runtime_milliseconds(fixture.tgid);
	final_user=final_system=0;
	task_group_cputime_milliseconds(worker,&final_user,&final_system);
	for(unsigned i=0;i<started_samplers;i++){
		if(final_runtime<fixture.samplers[i].max_runtime)failed++;
		if(final_group<fixture.samplers[i].last_group_runtime)failed++;
	}
	if(worker_started){
		if(task_join(worker,NULL))failed++;
		worker=NULL;
	}
	wall_elapsed=wall_end>=wall_start?wall_end-wall_start:0;
	if(final_runtime>wall_elapsed+RUNTIME_SNAPSHOT_SLACK_MS){
		log_error("FAIL: runtime snapshot grew past elapsed wall time");
		failed++;
	}
	if(final_user+final_system+3<final_runtime||
		final_user+final_system>final_runtime+3){
		log_error("FAIL: group cputime disagrees with final task runtime");
		failed++;
	}
	log_debug(
		"runtime snapshot: samplers=%u runtime=%"FMT_U64" ms group_cputime=%"FMT_U64"/%"FMT_U64" ms wall=%"FMT_U64" ms",
		sampler_count,final_runtime,final_user,final_system,wall_elapsed
	);
	if(failed)return EIO;
	return 0;
out:
	__atomic_store_n(&fixture.stop,true,__ATOMIC_RELEASE);
	if(worker_started)task_join(worker,NULL);
	else if(worker&&worker->state==TASK_NEW)task_free(worker);
	for(unsigned i=0;i<sampler_count;i++){
		if(!samplers[i])continue;
		if(i<started_samplers)task_join(samplers[i],NULL);
		else if(samplers[i]->state==TASK_NEW)task_free(samplers[i]);
	}
	return failed?:EIO;
}

REGISTER_DRIVER_SELFTEST(runtime_snapshot,"runtime-snapshot",
	"task CPU time snapshots stay monotonic and bounded across sleep and wake",
	runtime_snapshot_selftest,SELFTEST_DEFAULT);
