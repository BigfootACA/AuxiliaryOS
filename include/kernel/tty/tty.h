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
extern int tty_populate(void);
extern int tty_populate_backend(device*backend);
extern bool tty_is_initialized(void);
extern bool tty_console_backend_selected(const char*name,device*backend,bool*known);
extern int tty_register_port(const char*name,unsigned major_no,unsigned minor_no,device*backend);
/* As tty_register_port(), creating the node with mode at once (no later chmod). */
extern int tty_register_port_mode(const char*name,unsigned major_no,unsigned minor_no,device*backend,uint32_t mode);
/*
 * A stable name for a serial host: the next index of its driver's tty class,
 * reserved once (the same index on every later call). Registration of the
 * host's own tty, and of a private port named after it, use that index, so a
 * failed attempt never consumes a name.
 */
extern int tty_reserve_index(device*host,unsigned*index);
extern int tty_reserved_index(device*host,unsigned*index);
/*
 * One node named after host's reserved index (its driver's prefix), created
 * at mode, backed by dev, which must be a started serial device marked
 * features.private_tty. Never a console, a tty0 or tty alias, or a logger.
 */
extern int tty_register_private_port(device*dev,device*host,uint32_t mode);
extern int pty_init(void);
extern int pty_selftest(void);
struct file;
extern int pty_open_pair(struct file **master, struct file **slave, bool raw);
extern bool pty_is_slave(const struct file*file);
extern int pty_bind_session(struct file *slave, pid_t session, pid_t group);
extern int pty_set_window(struct file *master, unsigned int rows, unsigned int columns);
#if defined(HAVE_pid_t)
/*
 * Whether the current task may use the terminal of session, whose foreground
 * group is foreground, in a way that sends sig, SIGTTIN or SIGTTOU, to those
 * in its background: 0, EIO, or EINTR with sig sent to its group.
 */
extern int tty_job_control(pid_t session,pid_t foreground,int sig);
/* Drop controlling-terminal state when a session leader exits. */
extern void tty_release_session(pid_t sid);
extern void pty_release_session(pid_t sid);
/*
 * fo opened as the PTY slave that is the controlling terminal of session
 * sid, its operations made the slave's: 0, ENXIO when no PTY is that
 * session's, or the slave's open error.
 */
extern int pty_open_controlling(struct file*fo,pid_t sid);
#endif
#endif
