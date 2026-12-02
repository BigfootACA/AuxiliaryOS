/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kiosk-profile-test"
#include<errno.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/kiosk-guard.h>

static unsigned passed,failed;

static void kiosk_profile_check(bool ok,const char*description){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int kiosk_profile_selftest(void){
	kiosk_guard_status status;
	passed=failed=0;
	if(cmdline_lookup("kiosk_profile_behavior_test")>=0){
		kiosk_profile_check(!kiosk_guard_status_get(&status)&&
			status.state==KIOSK_GUARD_RECOVERY_LOCKED&&
			status.profile==KIOSK_GUARD_PROFILE_ONLINE_ONLY&&
			status.online_app_only,
			"a present invalid kiosk profile fails closed as online-only");
	}else passed++;
	log_info("kiosk profile self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(kiosk_profile,"kiosk-profile",
	"invalid kiosk profile fails closed",kiosk_profile_selftest,SELFTEST_DEFAULT);
