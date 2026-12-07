/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-battmgr-handoff-test"
#include<kernel/tests/selftest.h>
#include<kernel/task/handoff.h>
#include<kernel/core/cmdline.h>
#include"../../drivers/power/supply/qcom-battmgr/qcom-battmgr.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int selftest(void){
	if(cmdline_lookup("qcom_battmgr_handoff_test")<0)return ENOTSUP;
	passed=failed=0;
	qcom_pmic_glink_battmgr*battmgr=zalloc(sizeof(*battmgr));
	sched_handoff*handoff=NULL;
	task*worker=NULL;
	bool started=false;
	uintn_t flags;
	int r;
	if(!check(battmgr!=NULL,"allocate a battery-manager fixture"))goto done;
	completion_init(&battmgr->response,"qcom-battmgr-test-response");
	completion_init(&battmgr->event,"qcom-battmgr-test-event");
	spinlock_init(&battmgr->state_lock);
	worker=task_create_kernel_ex("qcom-battmgr-test",qcom_battmgr_worker,battmgr,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker!=NULL,"create the actual battery-manager worker"))goto done;
	if(!check(!task_start(worker),"start the battery-manager worker"))goto done;
	started=true;
	task_msleep(50);
	handoff=sched_handoff_prepare();
	if(!check(handoff!=NULL,"prepare a handoff with the idle worker waiting for events"))goto done;
	r=sched_handoff_begin(handoff,selftest_wait_budget());
	if(!r)r=sched_handoff_freeze(handoff,selftest_wait_budget());
	if(check(!r,"the idle battery-manager worker reaches a freeze point")){
		sched_handoff_info info={0};
		check(!sched_handoff_query(handoff,&info)&&info.frozen==info.participants,"every participant is frozen");
		check(!sched_handoff_cancel(handoff),"cancel the handoff");
	}
done:
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		check(!sched_handoff_destroy(handoff),"release the handoff transaction");
	}
	if(started){
		flags=spinlock_lock_irqsave(&battmgr->state_lock);
		battmgr->stopping=true;
		spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
		complete_all(&battmgr->event);
		do{
			r=task_join(worker,NULL);
		}while(r==EINTR);
		check(!r,"the worker leaves after rollback once stopping is set");
	}else if(worker)task_free(worker);
	free(battmgr);
	log_info("qcom-battmgr handoff self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_battmgr_handoff,"qcom-battmgr-handoff","battery-manager worker freezes for a machine handoff",selftest,SELFTEST_ALLOW_ENOTSUP);
