/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_BACKOFF_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_BACKOFF_H

#include<stdbool.h>
#include<stdint.h>

#define DESKTOP_SHELL_BACKOFF_MIN_MS 250U
#define DESKTOP_SHELL_BACKOFF_MAX_MS 8000U

/* When a failed call to another service may be tried again. */
typedef struct desktop_shell_backoff{
	uint64_t after_ms;
	uint32_t delay_ms;
}desktop_shell_backoff;

extern bool desktop_shell_backoff_due(const desktop_shell_backoff*backoff,uint64_t now_ms);
/* Each failure doubles the wait, up to DESKTOP_SHELL_BACKOFF_MAX_MS. */
extern void desktop_shell_backoff_failed(desktop_shell_backoff*backoff,uint64_t now_ms);
/* After a success, or when the service comes back. */
extern void desktop_shell_backoff_reset(desktop_shell_backoff*backoff);

#endif
