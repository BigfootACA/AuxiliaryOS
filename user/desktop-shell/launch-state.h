/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCH_STATE_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCH_STATE_H

#include<stdbool.h>
#include<stdint.h>
#include<sys/types.h>

extern bool desktop_shell_mobile_launch_refresh_needed(
	bool home,bool tasks_changed,bool launch_waiting
);
extern bool desktop_shell_launch_window_matches(
	const char*application,pid_t owner_pid,
	const char*launch_application,pid_t launch_pid
);
extern bool desktop_shell_launch_wait_expired(
	uint64_t now,uint64_t started,bool launch_waiting
);
extern bool desktop_shell_launch_timeout_should_abort(
	bool launch_waiting,bool window_present
);

#endif
