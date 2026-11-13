/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"backoff.h"

bool desktop_shell_backoff_due(const desktop_shell_backoff*backoff,uint64_t now_ms){
	return !backoff->after_ms||now_ms>=backoff->after_ms;
}

void desktop_shell_backoff_failed(desktop_shell_backoff*backoff,uint64_t now_ms){
	if(!backoff->delay_ms)
		backoff->delay_ms=DESKTOP_SHELL_BACKOFF_MIN_MS;
	else if(backoff->delay_ms<DESKTOP_SHELL_BACKOFF_MAX_MS/2U)
		backoff->delay_ms*=2U;
	else
		backoff->delay_ms=DESKTOP_SHELL_BACKOFF_MAX_MS;
	backoff->after_ms=now_ms+backoff->delay_ms;
}

void desktop_shell_backoff_reset(desktop_shell_backoff*backoff){
	backoff->after_ms=0;
	backoff->delay_ms=0;
}
