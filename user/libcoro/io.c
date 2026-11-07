/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fcntl.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include"private.h"

int __coro_fd_update(coro_fd*f){
	unsigned events=(f->reader?EPOLLIN|EPOLLRDHUP:0)|(f->writer?EPOLLOUT:0);
	if(f->fd<0)return __coro_fail(EBADF);
	if(events==f->events)return 0;
	int op=!events?EPOLL_CTL_DEL:f->events?EPOLL_CTL_MOD:EPOLL_CTL_ADD;
	if(__coro_poll_control(f->loop,op,f->fd,events,f->id)<0)return -1;
	f->events=events;
	return 0;
}

static void fd_unlink(coro_task*t){
	coro_fd*f=t->wait_object;
	if(f->reader==t)f->reader=NULL;
	if(f->writer==t)f->writer=NULL;
	__coro_fd_update(f);
}

void __coro_fd_event(coro_loop*l,uint64_t id,unsigned events){
	coro_fd*f;
	for(f=l->fds;f&&f->id!=id;f=f->next);
	if(!f)return;
	coro_task*reader=f->reader,*writer=f->writer;
	if(reader)reader->ready_events=events;
	if(writer)writer->ready_events=events;
	if(reader&&(events&(EPOLLIN|EPOLLRDHUP|EPOLLERR|EPOLLHUP)))__coro_wake(reader,0);
	if(writer&&writer!=reader&&(events&(EPOLLOUT|EPOLLERR|EPOLLHUP)))__coro_wake(writer,0);
}

static int fd_adopt(int fd,coro_fd**out,bool event){
	coro_loop*l=__coro_loop();
	struct stat st;
	int flags,fdflags;
	coro_fd*f;
	if(!l||!out||fd<0)return __coro_fail(EINVAL);
	size_t count=0;
	for(f=l->fds;f;f=f->next)count++;
	if(count>=l->config.max_tasks*4)return __coro_fail(EAGAIN);
	for(f=l->fds;f;f=f->next)if(f->fd==fd)return __coro_fail(EBUSY);
	int stat_error=fstat(fd,&st)<0?errno:0;
	if(stat_error&&(!event||stat_error!=EOPNOTSUPP))return __coro_fail(stat_error);
	if(!stat_error&&((S_ISREG(st.st_mode)&&!event)||S_ISDIR(st.st_mode)||
	   S_ISBLK(st.st_mode)))return __coro_fail(ENOTSUP);
	if((flags=fcntl(fd,F_GETFL))<0||(fdflags=fcntl(fd,F_GETFD))<0)return -1;
	if(!(f=calloc(1,sizeof(*f))))return -1;
	if(fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0||fcntl(fd,F_SETFD,fdflags|FD_CLOEXEC)<0){
		int error=errno;
		fcntl(fd,F_SETFL,flags);
		free(f);
		return __coro_fail(error);
	}
	f->loop=l,f->fd=fd,f->id=++l->next_id,f->references=1;
	f->owner=l->current;
	f->next=l->fds,l->fds=f;
	*out=f;
	return 0;
}

int coro_fd_adopt(int fd,coro_fd**out){return fd_adopt(fd,out,false);}
int coro_fd_adopt_event(int fd,coro_fd**out){return fd_adopt(fd,out,true);}

#ifdef CONFIG_SELFTEST
void(*coro_test_wait_hook)(void);
#endif

int coro_fd_interrupt(coro_fd*f){
	coro_loop*l=__coro_loop();
	if(!f||f->loop!=l)return __coro_fail(EINVAL);
	if(f->fd<0)return __coro_fail(EBADF);
	f->wait_generation++;
	if(f->reader)__coro_wake(f->reader,EINTR);
	return 0;
}

int coro_fd_number(const coro_fd*f){
	if(!f||f->loop!=__coro_loop())return __coro_fail(EINVAL);
	return f->fd;
}

int coro_fd_take(coro_fd*f){
	coro_loop*l=__coro_loop();
	if(!f||!l||!l->current||f->loop!=l)return __coro_fail(EINVAL);
	f->owner=l->current;
	return 0;
}

void __coro_fd_put(coro_fd*f){
	if(!--f->references)free(f);
}

int coro_fd_close(coro_fd*f){
	coro_loop*l=__coro_loop();
	if(!f||!l||f->loop!=l)return __coro_fail(EINVAL);
	if(f->reader)__coro_wake(f->reader,EBADF);
	if(f->writer)__coro_wake(f->writer,EBADF);
	coro_fd**p=&l->fds;
	while(*p!=f)p=&(*p)->next;
	*p=f->next;
	int r=f->fd<0?0:close(f->fd),error=errno;
	f->fd=-1;
	__coro_fd_put(f);
	errno=error;
	return r;
}

int coro_fd_detach(coro_fd*f,int*number){
	coro_loop*l=__coro_loop();
	if(!f||!number||!l||f->loop!=l)return __coro_fail(EINVAL);
	if(f->reader||f->writer)return __coro_fail(EBUSY);
	coro_fd**p=&l->fds;
	while(*p!=f)p=&(*p)->next;
	if(f->events&&__coro_poll_control(l,EPOLL_CTL_DEL,f->fd,0,0)<0)return -1;
	*p=f->next;
	*number=f->fd;
	f->fd=-1,f->events=0;
	__coro_fd_put(f);
	return 0;
}

int coro_wait_fd(coro_fd*f,unsigned events,coro_deadline deadline,unsigned*ready){
	coro_loop*l=__coro_loop();
	coro_task*t=l?l->current:NULL;
	if(!t||!f||f->loop!=l||!events||(events&~(EPOLLIN|EPOLLOUT)))return __coro_fail(EINVAL);
	f->references++;
	int r=-1;
	uint64_t generation=f->wait_generation;
	if(coro_checkpoint()<0)goto done;
#ifdef CONFIG_SELFTEST
	if(coro_test_wait_hook)coro_test_wait_hook();
#endif
	if(f->wait_generation!=generation){errno=EINTR;goto done;}
	if(f->fd<0){errno=EBADF;goto done;}
	if(((events&EPOLLIN)&&f->reader)||((events&EPOLLOUT)&&f->writer)){errno=EBUSY;goto done;}
	if(events&EPOLLIN)f->reader=t;
	if(events&EPOLLOUT)f->writer=t;
	t->wait_object=f,t->unlink=fd_unlink;
	r=__coro_fd_update(f);
	if(!r)r=__coro_suspend(CORO_WAIT_FD,__coro_deadline(deadline));
	if(t->unlink){int error=errno;__coro_unlink(t,r<0?error:0);errno=error;}
	if(!r&&ready)*ready=t->ready_events;
done:;
	int error=errno;
	__coro_fd_put(f);
	errno=error;
	return r;
}

static int io_start(coro_fd*f,coro_deadline deadline){
	if(!f||f->loop!=__coro_loop())return __coro_fail(EINVAL);
	if(coro_checkpoint()<0)return -1;
	if(f->fd<0)return __coro_fail(EBADF);
	return __coro_deadline(deadline)<=coro_now()?__coro_fail(ETIMEDOUT):0;
}

static ssize_t read_wait(coro_fd*f,void*buf,size_t size,coro_deadline deadline){
	for(;;){
		if(io_start(f,deadline)<0)return -1;
		if(size>65536)size=65536;
		ssize_t n=read(f->fd,buf,size);
		if(n>=0)return n;
		if(errno==EINTR)continue;
		if(errno!=EAGAIN&&errno!=EWOULDBLOCK)return -1;
		if(coro_wait_fd(f,EPOLLIN,deadline,NULL)<0)return -1;
	}
}

static ssize_t write_wait(coro_fd*f,const void*buf,size_t size,coro_deadline deadline){
	for(;;){
		if(io_start(f,deadline)<0)return -1;
		if(size>65536)size=65536;
		ssize_t n=send(f->fd,buf,size,MSG_NOSIGNAL);
		if(n<0&&errno==ENOTSOCK)n=write(f->fd,buf,size);
		if(n>=0)return n;
		if(errno==EINTR)continue;
		if(errno!=EAGAIN&&errno!=EWOULDBLOCK)return -1;
		if(coro_wait_fd(f,EPOLLOUT,deadline,NULL)<0)return -1;
	}
}

ssize_t coro_read(coro_fd*f,void*buf,size_t size,coro_deadline deadline){
	if(!f||f->loop!=__coro_loop())return __coro_fail(EINVAL);
	f->references++;
	ssize_t n=read_wait(f,buf,size,deadline);
	if(n>0)__coro_loop()->current->transferred+=(size_t)n;
	int error=errno;
	__coro_fd_put(f);
	errno=error;
	return n;
}

ssize_t coro_write(coro_fd*f,const void*buf,size_t size,coro_deadline deadline){
	if(!f||f->loop!=__coro_loop())return __coro_fail(EINVAL);
	f->references++;
	ssize_t n=write_wait(f,buf,size,deadline);
	if(n>0)__coro_loop()->current->transferred+=(size_t)n;
	int error=errno;
	__coro_fd_put(f);
	errno=error;
	return n;
}

int coro_write_all(coro_fd*f,const void*buf,size_t size,coro_deadline deadline,size_t*committed){
	if(!committed)committed=&(size_t){0};
	size_t done=0;
	int error=0;
	if(!f||f->loop!=__coro_loop())return __coro_fail(EINVAL);
	f->references++;
	*committed=0;
	while(done<size){
		size_t part=size-done;
		if(part>65536)part=65536;
		ssize_t n=coro_write(f,(const char*)buf+done,part,deadline);
		if(n<0){error=errno;break;}
		if(!n){error=EIO;break;}
		done+=n,*committed=done;
	}
	__coro_fd_put(f);
	return error?__coro_fail(error):0;
}

static int accept_wait(coro_fd*listener,struct sockaddr*peer,socklen_t*length,
	coro_deadline deadline,coro_fd**out
){
	if(!out)return __coro_fail(EINVAL);
	for(;;){
		if(io_start(listener,deadline)<0)return -1;
		int fd=accept4(listener->fd,peer,length,SOCK_NONBLOCK|SOCK_CLOEXEC);
		if(fd>=0){
			if(coro_fd_adopt(fd,out)==0)return 0;
			int error=errno;
			close(fd);
			return __coro_fail(error);
		}
		if(errno==EINTR)continue;
		if(errno!=EAGAIN&&errno!=EWOULDBLOCK){
			if(errno!=ECONNABORTED&&errno!=EPROTO&&errno!=ENOBUFS&&
			   errno!=EMFILE&&errno!=ENFILE)return -1;
			coro_deadline retry=coro_now()+10000000ULL;
			if(deadline<retry)retry=deadline;
			if(coro_sleep_until(retry)<0)return -1;
			continue;
		}
		if(coro_wait_fd(listener,EPOLLIN,deadline,NULL)<0)return -1;
	}
}

static int connect_wait(coro_fd*f,const struct sockaddr*peer,socklen_t length,coro_deadline deadline){
	if(io_start(f,deadline)<0)return -1;
	if(connect(f->fd,peer,length)==0)return 0;
	if(errno!=EINPROGRESS&&errno!=EINTR)return -1;
	if(coro_wait_fd(f,EPOLLOUT,deadline,NULL)<0)return -1;
	int error=0;
	socklen_t size=sizeof(error);
	if(getsockopt(f->fd,SOL_SOCKET,SO_ERROR,&error,&size)<0)return -1;
	return error?__coro_fail(error):0;
}

int coro_accept(coro_fd*f,struct sockaddr*peer,socklen_t*length,
	coro_deadline deadline,coro_fd**out
){
	if(!f||f->loop!=__coro_loop())return __coro_fail(EINVAL);
	f->references++;
	int r=accept_wait(f,peer,length,deadline,out),error=errno;
	__coro_fd_put(f);
	errno=error;
	return r;
}

int coro_connect(coro_fd*f,const struct sockaddr*peer,socklen_t length,coro_deadline deadline){
	if(!f||f->loop!=__coro_loop())return __coro_fail(EINVAL);
	f->references++;
	int r=connect_wait(f,peer,length,deadline),error=errno;
	if(r<0&&(error==ETIMEDOUT||error==ECANCELED)&&f->fd>=0){close(f->fd);f->fd=-1;}
	__coro_fd_put(f);
	errno=error;
	return r;
}
