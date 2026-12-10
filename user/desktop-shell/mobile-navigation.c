/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mobile-navigation.h"
#include <errno.h>

int desktop_shell_mobile_navigation_recents_tap(
	desktop_shell_mobile_navigation *navigation, bool recents_open,
	uint64_t now_ms, desktop_shell_mobile_recents_action *action
){
	bool quick;
	if(!navigation||!action){
		errno=EINVAL;
		return -1;
	}
	quick=navigation->recents_tap_valid&&now_ms>=navigation->last_recents_tap_ms&&
		now_ms-navigation->last_recents_tap_ms<=
		DESKTOP_SHELL_MOBILE_RECENTS_DOUBLE_TAP_MS;
	if(!recents_open){
		*action=DESKTOP_SHELL_MOBILE_RECENTS_OPEN;
		navigation->last_recents_tap_ms=now_ms;
		navigation->recents_tap_valid=true;
		return 0;
	}
	*action=quick?DESKTOP_SHELL_MOBILE_RECENTS_PREVIOUS:
		DESKTOP_SHELL_MOBILE_RECENTS_CLOSE;
	navigation->last_recents_tap_ms=0;
	navigation->recents_tap_valid=false;
	return 0;
}

bool desktop_shell_mobile_navigation_empty_tap(
	bool recents_open, bool target_is_workspace
){
	return recents_open&&target_is_workspace;
}
