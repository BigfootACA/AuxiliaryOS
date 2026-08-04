/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * TTY devices
 *
 */

#ifndef _KERNEL_TTY_H
#define _KERNEL_TTY_H
extern int tty_init(void);
#if defined(HAVE_pid_t)
/* Drop controlling-terminal state when a session leader exits. */
extern void tty_release_session(pid_t sid);
#endif
#endif
