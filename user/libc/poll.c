/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<poll.h>
#include<syscall.h>

#if WORD_SIZE==4
#define SYS_ppoll 414
#elif defined(__x86_64__)
#define SYS_ppoll 271
#else
#define SYS_ppoll 73
#endif

static int poll_sysret(intn_t value){
	if(value<0){errno=(int)-value;return -1;}
	return (int)value;
}

int ppoll(
	struct pollfd*fds,nfds_t nfds,const struct timespec*timeout,
	const sigset_t*mask
){
	/* Linux mutates the raw timeout argument; libc exposes const semantics. */
	struct timespec copy;
	const struct timespec*arg=NULL;
	if(timeout)copy=*timeout,arg=&copy;
	return poll_sysret(syscall(
		SYS_ppoll,(uintn_t)fds,(uintn_t)nfds,(uintn_t)arg,
		(uintn_t)mask,mask?sizeof(*mask):0
	));
}

int poll(struct pollfd*fds,nfds_t nfds,int timeout){
	struct timespec ts,*arg=NULL;
	if(timeout>=0){
		ts.tv_sec=timeout/1000;
		ts.tv_nsec=(int64_t)(timeout%1000)*1000000;
		arg=&ts;
	}
	return ppoll(fds,nfds,arg,NULL);
}
