// SPDX-License-Identifier: GPL-2.0-only
#define TAG "spin-table-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/soc/cpu/spin-table.h"

typedef struct spin_table_test_recorder{
	unsigned writes;
	unsigned syncs;
	unsigned wakes;
	uintn_t entry;
	bool order_error;
}spin_table_test_recorder;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void spin_table_test_write(void*context,uintn_t entry){
	spin_table_test_recorder*recorder=context;
	if(recorder->syncs||recorder->wakes)recorder->order_error=true;
	recorder->writes++,recorder->entry=entry;
}

static void spin_table_test_sync(void*context){
	spin_table_test_recorder*recorder=context;
	if(!recorder->writes||recorder->wakes)recorder->order_error=true;
	recorder->syncs++;
}

static void spin_table_test_wake(void*context){
	spin_table_test_recorder*recorder=context;
	if(!recorder->writes||!recorder->syncs)recorder->order_error=true;
	recorder->wakes++;
}

static bool spin_table_test_sequence(void){
	spin_table_test_recorder recorder={0};
	const spin_table_release_ops ops={
		.context=&recorder,.write=spin_table_test_write,
		.sync=spin_table_test_sync,.wake=spin_table_test_wake,
	};
	bool success=true;
	success=check(!spin_table_release(&ops,U(0x40080000))&&
		recorder.writes==1U&&recorder.syncs==1U&&recorder.wakes==1U&&
		recorder.entry==U(0x40080000)&&!recorder.order_error,
		"the release address is published before the wake event")&&success;
	success=check(spin_table_release(NULL,0)==EINVAL&&
		spin_table_release(&(spin_table_release_ops){0},0)==EINVAL,
		"incomplete spin-table operations are rejected")&&success;
	return success;
}

static int spin_table_selftest(void){
	passed=failed=0;
	(void)spin_table_test_sequence();
	log_info("Qualcomm spin-table self test: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(spin_table,"spin-table",
	"ARM64 spin-table secondary CPU release",
	spin_table_selftest,SELFTEST_DEFAULT);
