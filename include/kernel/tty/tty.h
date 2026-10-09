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
#include<stdbool.h>
#include<kernel/core/driver.h>
extern int tty_init(void);
extern bool tty_is_initialized(void);
extern int tty_register_port(const char*name,unsigned major_no,unsigned minor_no,device*backend);
extern int pty_init(void);
extern int pty_selftest(void);
#if defined(HAVE_pid_t)
/* Drop controlling-terminal state when a session leader exits. */
extern void tty_release_session(pid_t sid);
extern void pty_release_session(pid_t sid);
#endif
#endif
