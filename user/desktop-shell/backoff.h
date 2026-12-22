/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_BACKOFF_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_BACKOFF_H

#include<stdbool.h>
#include<stdint.h>

#define DESKTOP_SHELL_BACKOFF_MIN_MS 250U
#define DESKTOP_SHELL_BACKOFF_MAX_MS 8000U
/* A call that waits for its turn: from the first delay up to the longest, for half a minute. */
#define DESKTOP_SHELL_TURN_MIN_MS 50U
#define DESKTOP_SHELL_TURN_MAX_MS 1000U
#define DESKTOP_SHELL_TURN_LIMIT_MS 30000U

/* When a failed call to another service may be tried again. */
typedef struct desktop_shell_backoff{
	uint64_t after_ms;
	uint32_t delay_ms;
	uint32_t waited_ms;
	bool stopped;
}desktop_shell_backoff;

extern bool desktop_shell_backoff_due(const desktop_shell_backoff*backoff,uint64_t now_ms);
/* Each failure doubles the wait, up to DESKTOP_SHELL_BACKOFF_MAX_MS. */
extern void desktop_shell_backoff_failed(desktop_shell_backoff*backoff,uint64_t now_ms);
/* For a call that is not retried for ever: true the one time it stops, after failing for
 * DESKTOP_SHELL_TURN_LIMIT_MS. Stopped, it is not due until reset. */
extern bool desktop_shell_backoff_turn_failed(desktop_shell_backoff*backoff,uint64_t now_ms);
/* After a success, or when the service comes back. */
extern void desktop_shell_backoff_reset(desktop_shell_backoff*backoff);

#endif
