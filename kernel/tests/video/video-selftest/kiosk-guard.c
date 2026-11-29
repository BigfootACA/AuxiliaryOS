/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"video-selftest-private.h"
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task.h>
#include<kernel/core/boot-info.h>
#include<kernel/video/kiosk-guard.h>

static bool kiosk_ipc_denied(const char*method){
	uint8_t reply[128];
	size_t reply_len=0;
	int status=0;
	return !ipcbus_kconn_call(NULL,"/kernel/kiosk",method,NULL,0,
		reply,sizeof(reply),&reply_len,&status,0)&&status==-EPERM;
}

void test_kiosk_guard(void){
	task*caller=task_current();
	uint8_t role=caller?caller->aux_role:AUX_ROLE_NONE;
	uint64_t image=caller?caller->aux_role_image:0;
	char unit[sizeof(caller->aux_role_unit)];
	kiosk_guard_status status,baseline,normal;
	bool denied;

	if (!caller) {
		check(false, "kiosk guard selftest has a current task");
		return;
	}
	strlcpy(unit, caller->aux_role_unit, sizeof(unit));
	if(kiosk_guard_status_get(&baseline)){
		check(false,"capture guard baseline before any transition");
		return;
	}
	check(true,"capture guard baseline before any transition");
	status=baseline;
	denied = status.state == KIOSK_GUARD_NORMAL &&
		status.profile == KIOSK_GUARD_PROFILE_NORMAL &&
		!status.online_app_only;
	check(denied,
	      "ordinary boot profile starts normal without online-only policy");
	normal=baseline;
	check(!kiosk_guard_boot_init() && !kiosk_guard_status_get(&status) &&
		!memcmp(&status,&baseline,sizeof(status)),
	      "production boot handoff keeps an ordinary profile normal");
	uint32_t saved_policy=boot_info.kiosk_policy;
	bool saved_verified=boot_info.kiosk_policy_verified;
	boot_info_set_kiosk_policy(BOOT_KIOSK_POLICY_KIOSK,false);
	check(!kiosk_guard_boot_init() && !kiosk_guard_status_get(&status) &&
		status.state==KIOSK_GUARD_RECOVERY_LOCKED &&
		status.profile==KIOSK_GUARD_PROFILE_ONLINE_ONLY && status.online_app_only,
	      "production kiosk handoff without measured proof is recovery locked");
	boot_info.kiosk_policy=saved_policy;
	boot_info.kiosk_policy_verified=saved_verified;
	denied = kiosk_guard_boot_unavailable() == 0 &&
		!kiosk_guard_status_get(&status) &&
		status.state == KIOSK_GUARD_RECOVERY_LOCKED &&
		status.profile == KIOSK_GUARD_PROFILE_ONLINE_ONLY &&
		status.online_app_only && kiosk_guard_display_check(NULL) == EPERM &&
		kiosk_guard_input_check(false) == EPERM;
	check(denied,
	      "unavailable kiosk boot profile fences display and input");
	if (denied)
		log_info("kiosk guard selftest: unavailable profile fenced raw paths");
	baseline=status;
	caller->aux_role = AUX_ROLE_MANAGER;
	caller->aux_role_image = UINT64_C(1);
	strlcpy(caller->aux_role_unit, "other-manager",
		sizeof(caller->aux_role_unit));
	denied = kiosk_guard_activate() == EPERM &&
		kiosk_guard_recover() == EPERM && kiosk_ipc_denied("Activate") &&
		kiosk_ipc_denied("Recover") && !kiosk_guard_status_get(&status) &&
		!memcmp(&status, &baseline, sizeof(status));
	check(denied,
	      "manager-with-image cannot activate or recover kiosk");
	if (denied)
		log_info("kiosk guard selftest: manager-with-image IPC denied");
	caller->aux_role = AUX_ROLE_SERVICE;
	caller->aux_role_image = 0;
	strlcpy(caller->aux_role_unit, "kiosk-coordinatord",
		sizeof(caller->aux_role_unit));
	denied = kiosk_guard_activate() == EPERM &&
		kiosk_guard_recover() == EPERM && kiosk_ipc_denied("Activate") &&
		kiosk_ipc_denied("Recover") && !kiosk_guard_status_get(&status) &&
		!memcmp(&status, &baseline, sizeof(status));
	check(denied,
	      "unit-only coordinator cannot activate or recover kiosk");
	if (denied)
		log_info("kiosk guard selftest: unit-only coordinator IPC denied");
	caller->aux_role = role;
	caller->aux_role_image = image;
	strlcpy(caller->aux_role_unit, unit, sizeof(caller->aux_role_unit));
	check(!kiosk_guard_selftest_restore(&normal) &&
		!kiosk_guard_status_get(&status) &&
		status.state==KIOSK_GUARD_NORMAL&&
		status.profile==KIOSK_GUARD_PROFILE_NORMAL&&
		!status.online_app_only,
	      "kiosk guard selftest restores the global guard for later drivers");
}
