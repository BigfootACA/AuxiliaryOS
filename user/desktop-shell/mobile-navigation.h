/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_MOBILE_NAVIGATION_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_MOBILE_NAVIGATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <gui/wm-client.h>

#define DESKTOP_SHELL_MOBILE_RECENTS_DOUBLE_TAP_MS 350U

typedef enum desktop_shell_mobile_recents_action {
	DESKTOP_SHELL_MOBILE_RECENTS_OPEN,
	DESKTOP_SHELL_MOBILE_RECENTS_CLOSE,
	DESKTOP_SHELL_MOBILE_RECENTS_PREVIOUS,
} desktop_shell_mobile_recents_action;

typedef enum desktop_shell_mobile_tap_target {
	DESKTOP_SHELL_MOBILE_TAP_WORKSPACE,
	DESKTOP_SHELL_MOBILE_TAP_TASK_GRID,
	DESKTOP_SHELL_MOBILE_TAP_EMPTY_LABEL,
	DESKTOP_SHELL_MOBILE_TAP_TASK_CARD,
} desktop_shell_mobile_tap_target;

typedef struct desktop_shell_mobile_mru_entry {
	uint32_t id;
	uint64_t birth;
} desktop_shell_mobile_mru_entry;

#define DESKTOP_SHELL_MOBILE_MRU_MAX 64U

typedef struct desktop_shell_mobile_mru {
	desktop_shell_mobile_mru_entry items[DESKTOP_SHELL_MOBILE_MRU_MAX];
	size_t count;
} desktop_shell_mobile_mru;

typedef struct desktop_shell_mobile_navigation {
	uint64_t last_recents_tap_ms;
	bool recents_tap_valid;
} desktop_shell_mobile_navigation;

typedef enum desktop_shell_mobile_scroll_phase {
	DESKTOP_SHELL_MOBILE_SCROLL_BEGIN,
	DESKTOP_SHELL_MOBILE_SCROLL_MOTION,
	DESKTOP_SHELL_MOBILE_SCROLL_END,
} desktop_shell_mobile_scroll_phase;

typedef struct desktop_shell_mobile_scroll_state {
	int32_t offset_x;
	bool active;
	bool accessibility_suspended;
} desktop_shell_mobile_scroll_state;

/* Resolve one Recents button tap without delaying the first tap. */
extern int desktop_shell_mobile_navigation_recents_tap(
	desktop_shell_mobile_navigation *navigation, bool recents_open,
	uint64_t now_ms, desktop_shell_mobile_recents_action *action
);

/* An empty part of the task switcher dismisses it; cards keep their action. */
extern bool desktop_shell_mobile_navigation_empty_tap(
	bool recents_open, desktop_shell_mobile_tap_target target
);

extern int desktop_shell_mobile_mru_note(
	desktop_shell_mobile_mru *mru, uint32_t id, uint64_t birth
)__attribute__((weak));
extern int desktop_shell_mobile_mru_previous(
	const desktop_shell_mobile_mru *mru, uint32_t current_id,
	uint64_t current_birth, const struct wm_window_info *windows,
	size_t count, uint32_t *id, uint64_t *birth
)__attribute__((weak));
extern void desktop_shell_mobile_mru_clear(desktop_shell_mobile_mru *mru)
	__attribute__((weak));
extern int desktop_shell_mobile_navigation_previous_task(
	const desktop_shell_mobile_mru *mru, uint32_t current_id,
	uint64_t current_birth, const struct wm_window_info *windows,
	size_t count, uint32_t *id, uint64_t *birth
)	__attribute__((weak));

/* Resolve the one system bar named by an immersive edge reveal. */
extern bool desktop_shell_mobile_navigation_reveal_bars(
	uint32_t edge, bool *status_bar, bool *navigation_bar
)	__attribute__((weak));

/* Update the retained row state; true on the end event when a snapshot is due. */
extern bool desktop_shell_mobile_navigation_scroll_update(
	desktop_shell_mobile_scroll_state *state,
	desktop_shell_mobile_scroll_phase phase, int32_t offset_x
)	__attribute__((weak));

/* Defer app recovery until an open shade has been closed. */
extern bool desktop_shell_mobile_navigation_app_gone(
	bool app_view, bool shade_open, bool app_gone, bool *pending
)	__attribute__((weak));

/* Exercises the LVGL target ancestry and retained scroll callbacks in shell code. */
extern unsigned desktop_shell_mobile_production_selftest(void)__attribute__((weak));

#endif
