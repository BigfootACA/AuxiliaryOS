/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"video-selftest-private.h"
#include<kernel/task/task.h>
#include<kernel/video/kiosk-guard.h>

void test_kiosk_guard(void){
	task*caller=task_current();
	uint8_t role=caller?caller->aux_role:AUX_ROLE_NONE;
	uint64_t image=caller?caller->aux_role_image:0;
	char unit[sizeof(caller->aux_role_unit)];
	kiosk_guard_status status;
	bool denied;

	if (!caller) {
		check(false, "kiosk guard selftest has a current task");
		return;
	}
	strlcpy(unit, caller->aux_role_unit, sizeof(unit));
	denied = !kiosk_guard_status_get(&status) &&
		status.state == KIOSK_GUARD_NORMAL && status.online_app_only;
	check(denied,
	      "kiosk guard starts normal and advertises online-app-only");
	caller->aux_role = AUX_ROLE_MANAGER;
	caller->aux_role_image = UINT64_C(1);
	strlcpy(caller->aux_role_unit, "other-manager",
		sizeof(caller->aux_role_unit));
	check(kiosk_guard_activate() == EPERM &&
		kiosk_guard_recover() == EPERM,
	      "manager-with-image cannot activate or recover kiosk");
	caller->aux_role = AUX_ROLE_SERVICE;
	caller->aux_role_image = 0;
	strlcpy(caller->aux_role_unit, "kiosk-coordinatord",
		sizeof(caller->aux_role_unit));
	check(kiosk_guard_activate() == EPERM &&
		kiosk_guard_recover() == EPERM,
	      "unit-only coordinator cannot activate or recover kiosk");
	caller->aux_role = role;
	caller->aux_role_image = image;
	strlcpy(caller->aux_role_unit, unit, sizeof(caller->aux_role_unit));
}
