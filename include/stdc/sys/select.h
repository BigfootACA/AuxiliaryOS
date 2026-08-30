#ifndef _SYS_SELECT_H
#define _SYS_SELECT_H

#include<stdint.h>
#include<signal.h>
#include<time.h>
#include<sys/time.h>

#define FD_SETSIZE 1024
#define __FD_BITS (8*sizeof(unsigned long))

typedef struct fd_set{
	unsigned long bits[FD_SETSIZE/__FD_BITS];
}fd_set;

#define FD_ZERO(set) __builtin_memset((set),0,sizeof(fd_set))
#define FD_SET(fd,set) ((set)->bits[(unsigned)(fd)/__FD_BITS]|= \
	1UL<<((unsigned)(fd)%__FD_BITS))
#define FD_CLR(fd,set) ((set)->bits[(unsigned)(fd)/__FD_BITS]&= \
	~(1UL<<((unsigned)(fd)%__FD_BITS)))
#define FD_ISSET(fd,set) (!!((set)->bits[(unsigned)(fd)/__FD_BITS]& \
	(1UL<<((unsigned)(fd)%__FD_BITS))))

#ifdef USER
extern int select(
	int nfds,fd_set*restrict readfds,fd_set*restrict writefds,
	fd_set*restrict exceptfds,struct timeval*restrict timeout
);
extern int pselect(
	int nfds,fd_set*restrict readfds,fd_set*restrict writefds,
	fd_set*restrict exceptfds,const struct timespec*restrict timeout,
	const sigset_t*restrict mask
);
#endif

#endif
