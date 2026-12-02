// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#undef TAG
#define TAG "qcom-pcie-deferred-test"
#include<kernel/tests/selftest.h>

typedef struct qcom_deferred_test{
	qcom_pcie pcie;
	qcom_pcie_cfg cfg;
	device dev;
	unsigned prepares,readies,publishes,releases,diagnoses;
	unsigned entered,teardowns;
	bool hold,idle_timeout;
	completion release;
	int cancel_result;
	bool cancel_done;
}qcom_deferred_test;

static qcom_deferred_test*deferred_test(qcom_pcie*pcie){
	return container_of(pcie,qcom_deferred_test,pcie);
}

static int deferred_prepare(qcom_pcie*pcie){
	qcom_deferred_test*test=deferred_test(pcie);
	test->prepares++;
	if(test->idle_timeout)pcie->deferred.timeout_ms=0;
	return 0;
}

static bool deferred_ready(qcom_pcie*pcie){
	qcom_deferred_test*test=deferred_test(pcie);
	test->readies++;
	__atomic_store_n(&test->entered,1,__ATOMIC_RELEASE);
	if(test->hold)selftest_wait_completion(&test->release);
	return false;
}

static int deferred_publish(qcom_pcie*pcie){
	deferred_test(pcie)->publishes++;
	return 0;
}

static int deferred_release(qcom_pcie*pcie){
	deferred_test(pcie)->releases++;
	return 0;
}

static void deferred_diagnose(qcom_pcie*pcie){
	deferred_test(pcie)->diagnoses++;
}

static const struct qcom_pcie_link_ops deferred_ops={
	.prepare=deferred_prepare,.ready=deferred_ready,.publish=deferred_publish,
	.release=deferred_release,.diagnose=deferred_diagnose,
};

static void deferred_teardown(qcom_pcie*pcie){
	qcom_deferred_test*test=deferred_test(pcie);
	uintn_t flags;
	flags=spinlock_lock_irqsave(&pcie->deferred.lock);
	pcie->deferred.stopping=true;
	spinlock_unlock_irqrestore(&pcie->deferred.lock,flags);
	__atomic_store_n(&test->teardowns,1,__ATOMIC_RELEASE);
}

static qcom_deferred_test*deferred_setup(bool hold){
	qcom_deferred_test*test=zalloc(sizeof(*test));
	if(!test)return NULL;
	test->cfg.ip=QCOM_PCIE_2_7_0;
	test->pcie.dev=&test->dev;
	test->pcie.cfg=&test->cfg;
	test->dev.status=DEVICE_STARTED;
	test->hold=hold;
	completion_init(&test->release,"pcie-deferred-release");
	spinlock_init(&test->dev.lock);
	return test;
}

static bool deferred_wait(unsigned*value){
	selftest_wait_while(!__atomic_load_n(value,__ATOMIC_ACQUIRE))task_msleep(1);
	return __atomic_load_n(value,__ATOMIC_ACQUIRE)!=0;
}

static int deferred_cancel_worker(void*data){
	qcom_deferred_test*test=data;
	test->cancel_result=qcom_pcie_cancel_link(&test->pcie);
	__atomic_store_n(&test->cancel_done,true,__ATOMIC_RELEASE);
	return 0;
}

static int qcom_pcie_deferred_selftest(void){
	qcom_deferred_test*held=deferred_setup(true);
	qcom_deferred_test*teardown=deferred_setup(false);
	qcom_deferred_test*idle=deferred_setup(false);
	qcom_deferred_test*pending=deferred_setup(false);
	unsigned passed=0,failed=0;
	int r=EIO;
	task*canceler=NULL;
	bool cancel_started=false;
	if(!held||!teardown||!idle||!pending)goto out;
#define check(expr,what) do{ \
	if(!(expr)){ \
		failed++; \
		log_error("FAIL: %s",what); \
		goto out; \
	} \
	passed++; \
}while(0)
	check(!qcom_pcie_defer_link(&held->pcie,&deferred_ops),"queue an in-flight link worker");
	check(deferred_wait(&held->entered),"link worker reaches link polling");
	canceler=task_create_kernel_ex("pcie-deferred-cancel",deferred_cancel_worker,held,TASK_PRIORITY_DEFAULT,false);
	check(canceler&&!task_start(canceler),"start cancellation while the link worker is held");
	cancel_started=true;
	selftest_wait_loop("PCIe cancellation worker sleeps or exits"){
		sched_lock_acquire();
		bool settled=canceler->state==TASK_SLEEP||canceler->state==TASK_ZOMBIE;
		sched_lock_release();
		if(settled)break;
		task_msleep(1);
	}
	bool blocked=!__atomic_load_n(&held->cancel_done,__ATOMIC_ACQUIRE);
	complete(&held->release);
	int joined=selftest_task_join(canceler,NULL);
	canceler=NULL;
	check(blocked&&!joined&&!held->cancel_result,"cancellation waits for the in-flight worker");
	check(!held->pcie.deferred.enabled&&!held->pcie.deferred.queue,
	      "cancellation releases the deferred queue");
	check(!delayed_work_pending(&held->pcie.deferred.work)&&held->readies==1,
	      "the cancelled worker does not leave a retry pending");
	check(held->readies==1&&held->prepares==1&&!held->pcie.deferred.work.timer.armed,
	      "the cancelled worker does not run or requeue again");
	teardown->pcie.deferred.retry_test=deferred_teardown;
	check(!qcom_pcie_defer_link(&teardown->pcie,&deferred_ops),
	      "queue a worker with teardown injected before its retry");
	check(deferred_wait(&teardown->teardowns),"worker reaches the retry decision");
	flush_work(&teardown->pcie.deferred.work.work);
	check(!delayed_work_pending(&teardown->pcie.deferred.work),
	      "teardown starting at the retry decision prevents requeue");
	check(!qcom_pcie_cancel_link(&teardown->pcie),
	      "cancellation completes after the injected teardown");
	check(teardown->prepares==1&&teardown->readies==1&&!teardown->publishes&&
	      !teardown->releases&&!teardown->diagnoses,
	      "teardown does not publish or release the incomplete link");
	idle->idle_timeout=true;
	check(!qcom_pcie_defer_link(&idle->pcie,&deferred_ops),
	      "queue a link worker for an idle root");
	check(deferred_wait(&idle->diagnoses),"an idle root reports its link state once");
	check(deferred_wait(&idle->publishes),"an idle root publishes its empty host");
	selftest_wait_while(!__atomic_load_n(&idle->pcie.deferred.completed,__ATOMIC_ACQUIRE))task_msleep(1);
	flush_work(&idle->pcie.deferred.work.work);
	check(idle->publishes==1&&idle->diagnoses==1&&!idle->releases&&
	      __atomic_load_n(&idle->pcie.deferred.completed,__ATOMIC_ACQUIRE),
	      "an idle root publishes exactly once and stops polling");
	check(!qcom_pcie_cancel_link(&idle->pcie),"cancellation completes after an idle publish");
	pending->idle_timeout=true;
	pending->cfg.downstream_binding=true;
	check(!qcom_pcie_defer_link(&pending->pcie,&deferred_ops),
	      "queue a downstream-bound root without an endpoint");
	check(deferred_wait(&pending->diagnoses),"a downstream root reports its link state");
	selftest_wait_while(!__atomic_load_n(&pending->pcie.deferred.timed_out,__ATOMIC_ACQUIRE))task_msleep(1);
	check(!pending->publishes&&!__atomic_load_n(&pending->pcie.deferred.completed,__ATOMIC_ACQUIRE)&&
	      pending->pcie.deferred.timed_out,
	      "a downstream-bound root stays pending for its endpoint driver");
	check(!qcom_pcie_cancel_link(&pending->pcie),"cancellation completes for a pending downstream root");
	r=0;
out:
	if(held)complete_all(&held->release);
	if(canceler){
		if(cancel_started)selftest_task_join(canceler,NULL);
		else task_free(canceler);
	}
	if(held&&held->pcie.deferred.enabled)qcom_pcie_cancel_link(&held->pcie);
	if(teardown&&teardown->pcie.deferred.enabled)qcom_pcie_cancel_link(&teardown->pcie);
	if(idle&&idle->pcie.deferred.enabled)qcom_pcie_cancel_link(&idle->pcie);
	if(pending&&pending->pcie.deferred.enabled)qcom_pcie_cancel_link(&pending->pcie);
	free(held);
	free(teardown);
	free(idle);
	free(pending);
	if(failed)log_error("%u passed, %u failed",passed,failed);
	else if(r)log_error("deferred lifecycle self-test could not run");
	else log_debug("deferred lifecycle self-test passed: %u checks",passed);
	return r;
#undef check
}

REGISTER_DRIVER_SELFTEST(qcom_pcie_deferred,"qcom-pcie-deferred",
	"Qualcomm PCIe deferred link lifecycle",qcom_pcie_deferred_selftest,SELFTEST_DEFAULT);
