/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/epoll.h>
#include<syscall.h>

#if defined(__arm__)
#define SYS_epoll_create1 357
#define SYS_epoll_ctl 251
#define SYS_epoll_pwait 346
#elif defined(__x86_64__)
#define SYS_epoll_create1 291
#define SYS_epoll_ctl 233
#define SYS_epoll_pwait 281
#else
#define SYS_epoll_create1 20
#define SYS_epoll_ctl 21
#define SYS_epoll_pwait 22
#endif
#define SYS_epoll_pwait2 441

static int epoll_sysret(intn_t value){
	if(value<0){errno=(int)-value;return -1;}
	return (int)value;
}

int epoll_create1(int flags){
	return epoll_sysret(syscall(SYS_epoll_create1,(uintn_t)(intn_t)flags));
}

int epoll_create(int size){
	if(size<=0){errno=EINVAL;return -1;}
	return epoll_create1(0);
}

int epoll_ctl(int epfd,int op,int fd,struct epoll_event*event){
	return epoll_sysret(syscall(
		SYS_epoll_ctl,(uintn_t)(intn_t)epfd,(uintn_t)(intn_t)op,
		(uintn_t)(intn_t)fd,(uintn_t)event
	));
}

int epoll_pwait(
	int epfd,struct epoll_event*events,int maxevents,int timeout,
	const sigset_t*mask
){
	return epoll_sysret(syscall(
		SYS_epoll_pwait,(uintn_t)(intn_t)epfd,(uintn_t)events,
		(uintn_t)(intn_t)maxevents,(uintn_t)(intn_t)timeout,
		(uintn_t)mask,mask?sizeof(*mask):0
	));
}

int epoll_wait(int epfd,struct epoll_event*events,int maxevents,int timeout){
	return epoll_pwait(epfd,events,maxevents,timeout,NULL);
}

int epoll_pwait2(
	int epfd,struct epoll_event*events,int maxevents,
	const struct timespec*timeout,const sigset_t*mask
){
	struct timespec copy;
	const struct timespec*arg=NULL;
	if(timeout)copy=*timeout,arg=&copy;
	return epoll_sysret(syscall(
		SYS_epoll_pwait2,(uintn_t)(intn_t)epfd,(uintn_t)events,
		(uintn_t)(intn_t)maxevents,(uintn_t)arg,
		(uintn_t)mask,mask?sizeof(*mask):0
	));
}
