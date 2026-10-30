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
#define __WALL     0x40000000
#define __WCLONE   0x80000000
#define WIFEXITED(s)   (((s)&0x7f)==0)
#define WEXITSTATUS(s) (((s)>>8)&0xff)
#define WIFSIGNALED(s) (((s)&0x7f)!=0&&((s)&0x7f)!=0x7f)
#define WTERMSIG(s)    ((s)&0x7f)
#define WIFSTOPPED(s)  (((s)&0xff)==0x7f)
#define WSTOPSIG(s)    (((s)>>8)&0xff)
extern pid_t wait(int*status);
extern pid_t waitpid(pid_t pid,int*status,int options);
#endif
