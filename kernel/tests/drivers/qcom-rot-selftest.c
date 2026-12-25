/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The SDE rotator's job waits, on registers in plain memory: completions, late interrupts and a job that hangs. */
#define TAG "qcom-rot-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#if defined(CONFIG_BLIT_QCOM_ROT)
#include"../../drivers/interaction/display/blit2d/qcom-rot-hw.h"
#include"../../drivers/interaction/display/blit2d/qcom-rot-private.h"

#define ROT_REGS (QCOM_ROT_SDM845_WB0+PAGE_SIZE)

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: qcom-rot: %s",message);
	}
}

typedef struct rot_job{
	qcom_sde_rotator rot;
	uint8_t*regs;
	task*worker;
	int result;
	bool returned,removed;
}rot_job;

static volatile uint32_t*rot_reg(rot_job*job,unsigned offset){
	return (volatile uint32_t*)(job->regs+offset);
}

/* As the engine does: held over the whole operation. */
static int rot_worker(void*arg){
	rot_job*job=arg;
	job->result=ENODEV;
	if(qcom_sde_rotator_hold(&job->rot)){
		job->result=qcom_rot_test_run(&job->rot);
		qcom_sde_rotator_put(&job->rot);
	}
	__atomic_store_n(&job->returned,true,__ATOMIC_RELEASE);
	return 0;
}

static int rot_remover(void*arg){
	rot_job*job=arg;
	qcom_sde_rotator_drain(&job->rot);
	__atomic_store_n(&job->removed,true,__ATOMIC_RELEASE);
	return 0;
}

static bool rot_start(rot_job*job){
	job->returned=false;
	*rot_reg(job,QCOM_ROT_SDM845_CTL0+QCOM_ROT_CTL_START)=0;
	job->worker=task_create_kernel_ex("qcom-rot-job",rot_worker,job,TASK_PRIORITY_DEFAULT,false);
	return job->worker&&!task_start(job->worker);
}

/* The job's end and its interrupt, between the wait giving up and its look at the status. */
static void rot_end_late(qcom_sde_rotator*rot){
	rot_job*job=(rot_job*)rot;
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=QCOM_ROT_INTR_WB0_DONE;
	qcom_rot_test_irq(rot);
	/* As the hardware does on the handler's clear. */
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=0;
}

static void rot_late_test(rot_job*job){
	qcom_rot_test_timeout_hook=rot_end_late;
	bool started=rot_start(job);
	if(started)task_msleep(QCOM_ROT_JOB_TIMEOUT_MS*3);
	qcom_rot_test_timeout_hook=NULL;
	if(!started){
		check(false,"start a job that ends late");
		return;
	}
	check(__atomic_load_n(&job->returned,__ATOMIC_ACQUIRE)&&!job->result&&job->rot.ready,
		"a job its interrupt ended as the wait gave up succeeds");
	/* One still waiting for the cleared status is let go. */
	if(!__atomic_load_n(&job->returned,__ATOMIC_ACQUIRE))*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=QCOM_ROT_INTR_WB0_DONE;
	(void)selftest_task_join(job->worker,NULL);
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=0;
	job->rot.ready=true;
}

/* The job's end and its interrupt, once the wait has taken it for still running. */
static void rot_abandoned_test(rot_job*job){
	qcom_rot_test_abandon_hook=rot_end_late;
	bool started=rot_start(job);
	if(started)task_msleep(QCOM_ROT_JOB_TIMEOUT_MS*3);
	qcom_rot_test_abandon_hook=NULL;
	if(!started){
		check(false,"start a job that ends once given up on");
		return;
	}
	check(__atomic_load_n(&job->returned,__ATOMIC_ACQUIRE)&&job->result==ETIMEDOUT&&!job->rot.ready,
		"a job that ends as the rotator is given up on lets its caller go");
	/* One still waiting for the cleared status is let go. */
	if(!__atomic_load_n(&job->returned,__ATOMIC_ACQUIRE))*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=QCOM_ROT_INTR_WB0_DONE;
	(void)selftest_task_join(job->worker,NULL);
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=0;
	job->rot.ready=true;
}

static void rot_wait_tests(rot_job*job){
	/* A job that completes. */
	if(!rot_start(job)){
		check(false,"start a job");
		return;
	}
	selftest_wait_while(!*rot_reg(job,QCOM_ROT_SDM845_CTL0+QCOM_ROT_CTL_START))task_msleep(1);
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=QCOM_ROT_INTR_WB0_DONE;
	qcom_rot_test_irq(&job->rot);
	(void)selftest_task_join(job->worker,NULL);
	check(!job->result,"a job that completes succeeds");

	/* Its interrupt once more, with no job awaited: the next one must not be ended by it. */
	completion_reinit(&job->rot.job_done);
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=QCOM_ROT_INTR_WB0_DONE;
	qcom_rot_test_irq(&job->rot);
	check(wait_for_completion_timeout(&job->rot.job_done,5)==ETIMEDOUT,"a late interrupt completes nothing");
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=0;

	rot_late_test(job);
	rot_abandoned_test(job);

	/* A job queued behind one that disables the rotator touches no register. */
	PANIC_IF(mutex_lock(&job->rot.job_lock),"qcom-rot: cannot hold the job lock");
	bool started=rot_start(job);
	task_msleep(20);
	job->rot.ready=false;
	mutex_unlock(&job->rot.job_lock);
	if(!started){
		check(false,"start a queued job");
		return;
	}
	(void)selftest_task_join(job->worker,NULL);
	check(job->result==ENODEV&&!*rot_reg(job,QCOM_ROT_SDM845_CTL0+QCOM_ROT_CTL_START),
		"a queued job finds the rotator disabled and starts nothing");
	job->rot.ready=true;

	/* A job that does not end in time, then a removal while its caller is held. */
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=0;
	*rot_reg(job,QCOM_ROT_REG_INTR_EN)=QCOM_ROT_INTR_WB0_DONE;
	if(!rot_start(job)){
		check(false,"start a job to hang");
		return;
	}
	task_msleep(QCOM_ROT_JOB_TIMEOUT_MS*3);
	check(!__atomic_load_n(&job->returned,__ATOMIC_ACQUIRE),"the caller keeps its buffers while the job runs");
	check(!job->rot.ready&&!qcom_sde_rotator_hold(&job->rot)&&!*rot_reg(job,QCOM_ROT_REG_INTR_EN),
		"and the rotator takes no other job, its interrupt off");
	task*remover=task_create_kernel_ex("qcom-rot-remove",rot_remover,job,TASK_PRIORITY_DEFAULT,false);
	PANIC_IF(!remover||task_start(remover),"qcom-rot: cannot start a removal");
	task_msleep(1200);
	check(!__atomic_load_n(&job->removed,__ATOMIC_ACQUIRE),"a removal waits for the job");
	*rot_reg(job,QCOM_ROT_REG_INTR_STATUS)=QCOM_ROT_INTR_WB0_DONE;
	(void)selftest_task_join(job->worker,NULL);
	(void)selftest_task_join(remover,NULL);
	check(job->result==ETIMEDOUT&&job->removed&&!job->rot.users,"once the job ends, it fails and the removal ends");
}

/* Hardware the driver cannot program is refused before any of its resources is asked for. */
static void rot_probe_test(rot_job*job){
	static qcom_sde_rotator rot;
	static device_mem mdp,vbif;
	static device dev;
	mdp.base=vbif.base=(uint64_t)(uintptr_t)job->regs;
	mdp.length=vbif.length=ROT_REGS;
	mdp.next=&vbif;
	dev.res=&mdp;
	dev.data=&rot;
	int r=qcom_rot_test_probe(&dev);
	check(r==ENODEV&&!rot.ready&&!qcom_sde_rotator_instance(),"the probe refuses the hardware with ENODEV");
}

static int qcom_rot_selftest(void){
	static rot_job job;
	passed=failed=0;
	memzero(&job,sizeof(job));
	job.regs=zalloc(ROT_REGS);
	if(!job.regs)return ENOMEM;
	job.rot.mdp=job.regs;
	job.rot.ready=true;
	mutex_init(&job.rot.job_lock,"qcom-rot-test");
	completion_init(&job.rot.job_done,"qcom-rot-test");
	spinlock_init(&job.rot.irq_lock);
	job.rot.idle=(wait_queue)wait_queue_initiator("qcom-rot-test");
	rot_wait_tests(&job);
	rot_probe_test(&job);
	free(job.regs);
	log_info("qcom-rot self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_rot,"qcom-rot","SDE rotator job waits",qcom_rot_selftest,SELFTEST_DEFAULT);
#endif
