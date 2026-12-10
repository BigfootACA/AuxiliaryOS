/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_MOBILE_NAVIGATION_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_MOBILE_NAVIGATION_H

#include <stdbool.h>
#include <stdint.h>

#define DESKTOP_SHELL_MOBILE_RECENTS_DOUBLE_TAP_MS 350U

typedef enum desktop_shell_mobile_recents_action {
	DESKTOP_SHELL_MOBILE_RECENTS_OPEN,
	DESKTOP_SHELL_MOBILE_RECENTS_CLOSE,
	DESKTOP_SHELL_MOBILE_RECENTS_PREVIOUS,
} desktop_shell_mobile_recents_action;

typedef struct desktop_shell_mobile_navigation {
	uint64_t last_recents_tap_ms;
	bool recents_tap_valid;
} desktop_shell_mobile_navigation;

/* Resolve one Recents button tap without delaying the first tap. */
extern int desktop_shell_mobile_navigation_recents_tap(
	desktop_shell_mobile_navigation *navigation, bool recents_open,
	uint64_t now_ms, desktop_shell_mobile_recents_action *action
);

/* An empty part of the task switcher dismisses it; cards keep their action. */
extern bool desktop_shell_mobile_navigation_empty_tap(
	bool recents_open, bool target_is_workspace
);

#endif
