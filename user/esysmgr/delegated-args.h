/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_ESYSMGR_DELEGATED_ARGS_H
#define AUXILIARYOS_USER_ESYSMGR_DELEGATED_ARGS_H
#include<ipcbus.h>
#include<sys/types.h>

/* Room for the fixed options and for --input of several dozen devices. */
#define DELEGATED_ARGS_MAX 160U
#define DELEGATED_ARG_MAX 256U

/*
 * The argv of role's program path on display: its own options first, then
 * args, an array of strings or nothing. session_pid is the only process
 * --session-pid may name. Returns 0, or EINVAL, E2BIG or ENOMEM.
 */
extern int delegated_argv_build(
	const char*role,const char*path,const char*display,ipcbus_view args,pid_t session_pid,char***argv
);
extern void delegated_argv_free(char**argv);

#endif
