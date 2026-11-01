/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#ifndef _SYS_WAIT_H
#define _SYS_WAIT_H
#include<stdint.h>
#define WNOHANG    1
#define WUNTRACED  2
#define WCONTINUED 8
#define __WNOTHREAD 0x20000000
#define __WALL     0x40000000
#define __WCLONE   0x80000000
#define WEXITED    4
#define WSTOPPED   2
#define WNOWAIT    0x01000000
#define P_ALL      0
#define P_PID      1
#define P_PGID     2
#define P_PIDFD    3
#define CLD_EXITED    1
#define CLD_KILLED    2
#define CLD_DUMPED    3
#define CLD_TRAPPED   4
#define CLD_STOPPED   5
#define CLD_CONTINUED 6
typedef struct __siginfo siginfo_t;
#define WIFEXITED(s)   (((s)&0x7f)==0)
#define WEXITSTATUS(s) (((s)>>8)&0xff)
#define WIFSIGNALED(s) (((s)&0x7f)!=0&&((s)&0x7f)!=0x7f)
#define WTERMSIG(s)    ((s)&0x7f)
#define WIFSTOPPED(s)  (((s)&0xff)==0x7f)
#define WIFCONTINUED(s) ((s)==0xffff)
#define WSTOPSIG(s)    (((s)>>8)&0xff)
extern pid_t wait(int*status);
extern pid_t waitpid(pid_t pid,int*status,int options);
extern int waitid(int which,pid_t pid,siginfo_t*info,int options);
#endif
