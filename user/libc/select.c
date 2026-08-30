/* select(2) compatibility implemented over the poll wait infrastructure. */
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<errno.h>
#include<poll.h>
#include<sys/select.h>

static int select_common(
	int nfds,fd_set*readfds,fd_set*writefds,fd_set*exceptfds,
	const struct timespec*timeout,const sigset_t*mask
){
	struct pollfd*pollfds=NULL;
	int fd,count=0,result,ready=0;
	if(nfds<0||nfds>FD_SETSIZE){errno=EINVAL;return -1;}
	if(timeout&&(timeout->tv_sec<0||timeout->tv_nsec<0||
	   timeout->tv_nsec>=1000000000L)){errno=EINVAL;return -1;}
	for(fd=0;fd<nfds;fd++)if(
		(readfds&&FD_ISSET(fd,readfds))||
		(writefds&&FD_ISSET(fd,writefds))||
		(exceptfds&&FD_ISSET(fd,exceptfds))
	)count++;
	if(count&&!(pollfds=calloc((size_t)count,sizeof(*pollfds))))return -1;
	for(fd=0,count=0;fd<nfds;fd++){
		short events=0;
		if(readfds&&FD_ISSET(fd,readfds))events|=POLLIN;
		if(writefds&&FD_ISSET(fd,writefds))events|=POLLOUT;
		if(exceptfds&&FD_ISSET(fd,exceptfds))events|=POLLPRI;
		if(!events)continue;
		pollfds[count].fd=fd;
		pollfds[count].events=events;
		count++;
	}
	result=ppoll(pollfds,(nfds_t)count,timeout,mask);
	if(result<0){free(pollfds);return -1;}
	if(readfds)FD_ZERO(readfds);
	if(writefds)FD_ZERO(writefds);
	if(exceptfds)FD_ZERO(exceptfds);
	for(fd=0;fd<count;fd++){
		short events=pollfds[fd].revents;
		int descriptor=pollfds[fd].fd;
		int descriptor_ready=0;
		if(readfds&&(events&(POLLIN|POLLHUP|POLLERR))){
			FD_SET(descriptor,readfds);descriptor_ready=1;
		}
		if(writefds&&(events&(POLLOUT|POLLERR))){
			FD_SET(descriptor,writefds);descriptor_ready=1;
		}
		if(exceptfds&&(events&POLLPRI)){
			FD_SET(descriptor,exceptfds);descriptor_ready=1;
		}
		if(events&POLLNVAL){free(pollfds);errno=EBADF;return -1;}
		ready+=descriptor_ready;
	}
	free(pollfds);
	return ready;
}

int pselect(
	int nfds,fd_set*restrict readfds,fd_set*restrict writefds,
	fd_set*restrict exceptfds,const struct timespec*restrict timeout,
	const sigset_t*restrict mask
){
	return select_common(nfds,readfds,writefds,exceptfds,timeout,mask);
}

int select(
	int nfds,fd_set*restrict readfds,fd_set*restrict writefds,
	fd_set*restrict exceptfds,struct timeval*restrict timeout
){
	struct timespec value,*argument=NULL;
	if(timeout){
		if(timeout->tv_sec<0||timeout->tv_usec<0||timeout->tv_usec>=1000000){
			errno=EINVAL;return -1;
		}
		value.tv_sec=timeout->tv_sec;
		value.tv_nsec=timeout->tv_usec*1000;
		argument=&value;
	}
	return select_common(nfds,readfds,writefds,exceptfds,argument,NULL);
}
