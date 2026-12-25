/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "tty"
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/restart.h>
#include<kernel/task/signal.h>
#include<kernel/tty/tty.h>

int tty_job_control(pid_t session,pid_t foreground,int sig){
	task*t=task_current();
	pid_t pgid,sid;
	// a terminal has background processes only in the session it is the controlling terminal of
	if(!t||!t->signals||!session||!foreground)return 0;
	if(task_job_ids(t,&pgid,&sid)||sid!=session||pgid==foreground)return 0;
	if(signal_is_held(t,sig))return sig==SIGTTIN?EIO:0;
	if(task_pgrp_orphaned(pgid))return EIO;
	(void)signal_send_pgrp(pgid,sig);
	// made again once continued, by then maybe in the foreground
	return syscall_restart_mark(SYSCALL_RESTART_SYS);
}
