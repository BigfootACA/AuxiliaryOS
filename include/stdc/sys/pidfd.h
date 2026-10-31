/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_PIDFD_H
#define _SYS_PIDFD_H
#include<sys/types.h>
#include<signal.h>

extern int pidfd_open(pid_t pid,unsigned int flags);
extern int pidfd_send_signal(int fd,int sig,const siginfo_t*info,unsigned int flags);
#endif
