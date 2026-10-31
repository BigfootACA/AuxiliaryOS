/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<syscall.h>
#include<sys/pidfd.h>

int pidfd_open(pid_t pid,unsigned int flags){
	long r=syscall(434,(uintptr_t)pid,(uintptr_t)flags,0,0,0,0);
	if(r<0){errno=(int)-r;return -1;}
	return (int)r;
}

int pidfd_send_signal(int fd,int sig,const siginfo_t*info,unsigned int flags){
	long r=syscall(424,(uintptr_t)fd,(uintptr_t)sig,(uintptr_t)info,(uintptr_t)flags,0,0);
	if(r<0){errno=(int)-r;return -1;}
	return 0;
}
