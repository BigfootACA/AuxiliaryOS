/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_ACTIVITY_H
#define AUXILIARYOS_GUI_ACTIVITY_H

#include<stdbool.h>
#include<stdint.h>
#include<sys/window.h>

#ifdef __cplusplus
extern "C"{
#endif

extern bool gui_window_event_is_activity(const struct window_event*event);
extern uint64_t gui_window_event_activity_ms(const struct window_event*event);
extern uint64_t gui_activity_merge(uint64_t current_ms,uint64_t candidate_ms);
extern bool gui_activity_expired(
	uint64_t now_ms,uint64_t activity_ms,uint64_t timeout_ms
);

#ifdef __cplusplus
}
#endif

#endif
