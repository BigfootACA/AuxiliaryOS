/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "nvme-timeout-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/nvme/nvme-timeout.h"

typedef struct nvme_recovery_fake{
	bool failed;
	bool recovering;
	int abort_result;
	int reset_result;
	unsigned aborts;
	unsigned resets;
	uint16_t queue_id;
	uint16_t command_id;
}nvme_recovery_fake;

static int fake_abort(void*argument,uint16_t queue_id,uint16_t command_id){
	nvme_recovery_fake*fake=argument;
	fake->aborts++;
	fake->queue_id=queue_id;
	fake->command_id=command_id;
	return fake->abort_result;
}

static int fake_reset(void*argument){
	nvme_recovery_fake*fake=argument;
	fake->resets++;
	return fake->reset_result;
}

static int fake_io(nvme_recovery_fake*fake){
	return fake->failed||fake->recovering?EIO:0;
}

static int nvme_timeout_selftest(void){
	nvme_recovery_fake fake={0};
	unsigned passed=0,failed=0;
	int r=nvme_timeout_recover(
		&fake.failed,&fake.recovering,&fake,fake_abort,fake_reset,1,42
	);
	if(!r&&!fake.failed&&!fake.recovering&&fake.aborts==1&&!fake.resets&&
		fake.queue_id==1&&fake.command_id==42&&!fake_io(&fake))passed++;
	else failed++;
	fake=(nvme_recovery_fake){.abort_result=EIO};
	r=nvme_timeout_recover(
		&fake.failed,&fake.recovering,&fake,fake_abort,fake_reset,0,43
	);
	if(!r&&!fake.failed&&!fake.recovering&&fake.aborts==1&&fake.resets==1&&
		fake.queue_id==0&&fake.command_id==43&&!fake_io(&fake))passed++;
	else failed++;
	fake=(nvme_recovery_fake){.abort_result=EIO,.reset_result=EIO};
	r=nvme_timeout_recover(
		&fake.failed,&fake.recovering,&fake,fake_abort,fake_reset,1,44
	);
	if(r&&fake.failed&&!fake.recovering&&fake.aborts==1&&fake.resets==1&&fake_io(&fake))passed++;
	else failed++;
	if(failed)log_error("FAIL: NVMe timeout abort/reset recovery state");
	log_info("NVMe timeout recovery self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(nvme_timeout,"nvme-timeout",
	"NVMe per-command timeout recovery",nvme_timeout_selftest,SELFTEST_DEFAULT);
