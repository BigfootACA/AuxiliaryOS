/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The RGA's job waits, on registers in plain memory: completions, late interrupts and a reset that fails. */
#define TAG "rga-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#if defined(CONFIG_BLIT_RGA)
#include"../../drivers/interaction/display/blit2d/rga-private.h"

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: rga: %s",message);
	}
}

typedef struct rga_job{
	rockchip_rga rga;
	task*worker;
	int result;
	bool returned,removed;
}rga_job;

/* The three resets, told apart by their handles; the first one fails until allowed to work. */
static unsigned reset_calls[3];
static bool core_reset_works;

static int test_reset(reset_control*reset){
	unsigned which=(unsigned)(uintptr_t)reset-1U;
	__atomic_add_fetch(&reset_calls[which],1,__ATOMIC_RELAXED);
	return which||__atomic_load_n(&core_reset_works,__ATOMIC_ACQUIRE)?0:EIO;
}

/* As the fill and copy entries do: held over the whole operation. */
static int rga_worker(void*arg){
	rga_job*job=arg;
	job->result=ENODEV;
	if(rockchip_rga_hold(&job->rga)){
		job->result=rga_test_run(&job->rga);
		rockchip_rga_put(&job->rga);
	}
	__atomic_store_n(&job->returned,true,__ATOMIC_RELEASE);
	return 0;
}

static int rga_remover(void*arg){
	rga_job*job=arg;
	rockchip_rga_drain(&job->rga);
	__atomic_store_n(&job->removed,true,__ATOMIC_RELEASE);
	return 0;
}

static bool rga_start(rga_job*job){
	job->returned=false;
	/* There are no clocks: each job finds them on. */
	job->rga.clocks_on=true;
	rga_write(&job->rga,RGA_CMD_CTRL,0);
	job->worker=task_create_kernel_ex("rga-job",rga_worker,job,TASK_PRIORITY_DEFAULT,false);
	return job->worker&&!task_start(job->worker);
}

/* The job's end and its interrupt, between the wait giving up and the job being taken back. */
static void rga_end_late(rockchip_rga*rga){
	rga_write(rga,RGA_INT,0x4);
	rga_test_irq(rga);
	/* As the hardware does on the handler's clear. */
	rga_write(rga,RGA_INT,0);
}

static void rga_late_test(rga_job*job){
	/* A job taken for stuck resets the engine: let that work. */
	core_reset_works=true;
	memzero(reset_calls,sizeof(reset_calls));
	rga_test_timeout_hook=rga_end_late;
	bool started=rga_start(job);
	if(started)(void)selftest_task_join(job->worker,NULL);
	rga_test_timeout_hook=NULL;
	check(started&&!job->result&&job->rga.ready&&!reset_calls[0],
		"a job its interrupt ended as the wait gave up succeeds");
}

static void rga_wait_tests(rga_job*job){
	rockchip_rga*rga=&job->rga;
	if(!rga_start(job)){
		check(false,"start a job");
		return;
	}
	selftest_wait_while(!rga_read(rga,RGA_CMD_CTRL))task_msleep(1);
	rga_write(rga,RGA_INT,0x4);
	rga_test_irq(rga);
	(void)selftest_task_join(job->worker,NULL);
	check(!job->result,"a job that completes succeeds");

	/* Its interrupt once more, with no job awaited: the next one must not be ended by it. */
	completion_reinit(&rga->job_done);
	rga_write(rga,RGA_INT,0x4);
	rga_test_irq(rga);
	check(wait_for_completion_timeout(&rga->job_done,5)==ETIMEDOUT,"a late interrupt completes nothing");

	rga_late_test(job);

	/* A job that never ends, and a core reset that fails. */
	core_reset_works=false;
	memzero(reset_calls,sizeof(reset_calls));
	if(!rga_start(job)){
		check(false,"start a job to get stuck");
		return;
	}
	task_msleep(900);
	check(reset_calls[0]&&reset_calls[1]&&reset_calls[2],"every reset is tried after a failed one");
	check(!__atomic_load_n(&job->returned,__ATOMIC_ACQUIRE),"the caller keeps its buffers while a reset fails");
	check(!rga->ready&&!rockchip_rga_hold(rga),"and the engine takes no other job");
	task*remover=task_create_kernel_ex("rga-remove",rga_remover,job,TASK_PRIORITY_DEFAULT,false);
	PANIC_IF(!remover||task_start(remover),"rga: cannot start a removal");
	task_msleep(1200);
	check(!__atomic_load_n(&job->removed,__ATOMIC_ACQUIRE),"a removal waits for the job");
	__atomic_store_n(&core_reset_works,true,__ATOMIC_RELEASE);
	(void)selftest_task_join(job->worker,NULL);
	(void)selftest_task_join(remover,NULL);
	check(job->result==ETIMEDOUT&&job->removed&&!rga->users,"once the resets take, the job fails and the removal ends");
}

static int rga_selftest(void){
	static rga_job job;
	rockchip_rga*rga=&job.rga;
	passed=failed=0;
	memzero(&job,sizeof(job));
	rga->regs=zalloc(PAGE_SIZE);
	rga->cmdbuf=zalloc(PAGE_SIZE);
	if(!rga->regs||!rga->cmdbuf){
		free(rga->regs);
		free(rga->cmdbuf);
		return ENOMEM;
	}
	rga->ready=true;
	for(uintptr_t i=1;i<4;i++)
		*(i==1?&rga->core_reset:i==2?&rga->axi_reset:&rga->ahb_reset)=(reset_control*)i;
	mutex_init(&rga->job_lock,"rga-test");
	completion_init(&rga->job_done,"rga-test");
	spinlock_init(&rga->irq_lock);
	rga->idle=(wait_queue)wait_queue_initiator("rga-test");
	check(rga_hw_reachable(0xfffff000U,PAGE_SIZE)&&!rga_hw_reachable(0xfffff000U,PAGE_SIZE+1U)&&
		!rga_hw_reachable((uintn_t)1ULL<<32,PAGE_SIZE),"memory past 32 bits is not given to the engine");
	rga_test_reset_hook=test_reset;
	rga_wait_tests(&job);
	rga_test_reset_hook=NULL;
	free(rga->regs);
	free(rga->cmdbuf);
	log_info("rga self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(rga,"rga","RGA job waits",rga_selftest,SELFTEST_DEFAULT);
#endif
