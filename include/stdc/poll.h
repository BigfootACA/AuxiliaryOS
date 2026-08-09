/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _POLL_H
#define _POLL_H
#include<stdint.h>

typedef unsigned long nfds_t;

#define POLLIN      0x0001
#define POLLPRI     0x0002
#define POLLOUT     0x0004
#define POLLERR     0x0008
#define POLLHUP     0x0010
#define POLLNVAL    0x0020
#define POLLRDNORM  0x0040
#define POLLRDBAND  0x0080
#define POLLWRNORM  0x0100
#define POLLWRBAND  0x0200
#define POLLMSG     0x0400
#define POLLREMOVE  0x1000
#define POLLRDHUP   0x2000

struct pollfd{
	int fd;
	short events;
	short revents;
};

#ifdef USER
#include<signal.h>
#include<time.h>
extern int poll(struct pollfd*fds,nfds_t nfds,int timeout);
extern int ppoll(
	struct pollfd*fds,nfds_t nfds,const struct timespec*timeout,
	const sigset_t*mask
);
#endif
#endif
