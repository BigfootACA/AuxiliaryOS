/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dwc3-host-handoff-test"
#include"../../drivers/usb/dwc3/dwc3-host/dwc3-host.h"
#include<kernel/tests/selftest.h>
#include<kernel/task/handoff.h>
#include<kernel/core/cmdline.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int selftest(void){
	if(cmdline_lookup("dwc3_host_handoff_test")<0)return ENOTSUP;
	passed=failed=0;
	dwc3_host*host=zalloc(sizeof(*host));
	sched_handoff*handoff=NULL;
	bool started=false;
	int r;
	if(!check(host!=NULL,"allocate a host fixture"))goto done;
	mutex_init(&host->role_lock,"dwc3-host-handoff-test");
	host->role_wait=(wait_queue)wait_queue_initiator("dwc3-host-handoff-test");
	host->legacy_extcon=true;
	if(!check(!dwc3_start_connector_monitor(host)&&host->role_task,"start the actual Type-C role worker"))goto done;
	started=true;
	task_msleep(50);
	handoff=sched_handoff_prepare();
	if(!check(handoff!=NULL,"prepare a handoff with the idle role worker waiting"))goto done;
	r=sched_handoff_begin(handoff,selftest_wait_budget());
	if(!r)r=sched_handoff_freeze(handoff,selftest_wait_budget());
	if(check(!r,"the idle role worker reaches a freeze point")){
		sched_handoff_info info={0};
		check(!sched_handoff_query(handoff,&info)&&info.frozen==info.participants,"every participant is frozen");
		check(!sched_handoff_cancel(handoff),"cancel the handoff");
	}
done:
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		check(!sched_handoff_destroy(handoff),"release the handoff transaction");
	}
	if(started)check(!dwc3_stop_connector_monitor(host),"the role worker leaves after rollback once stopping is set");
	free(host);
	log_info("dwc3 host handoff self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dwc3_host_handoff,"dwc3-host-handoff","DWC3 Type-C role worker freezes for a machine handoff",selftest,SELFTEST_ALLOW_ENOTSUP);
