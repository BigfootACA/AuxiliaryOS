/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro-process.h>
#include<sys/pidfd.h>
#include<sys/wait.h>
#include<sys/socket.h>
#include<fcntl.h>
#include<poll.h>
#include<pthread.h>
#include<sys/ioctl.h>
#include<termios.h>
#include"private.h"

extern char**environ;

#define PROCESS_ARGS_MAX 16
#define PROCESS_STRING_MAX ((PROCESS_ARGS_MAX+1)*2)
#define PROCESS_DATA_MAX 8192
#define PROCESS_LAUNCHER_RETRY_NS 1000000ULL

typedef struct process_request{
	uint32_t length;
	uint16_t path_length;
	uint16_t lengths[PROCESS_STRING_MAX];
	uint8_t argc,envc;
	uint8_t input,output,error,controlling_terminal;
	uint8_t data[PROCESS_DATA_MAX];
}process_request;

enum process_reply_type{PROCESS_REPLY_PID,PROCESS_REPLY_EXIT,PROCESS_REPLY_ERROR};
typedef struct process_reply{
	int type,pid,status,error;
}process_reply;

struct coro_launcher{
	int control;
	pid_t pid;
};

struct coro_process{
	coro_loop*loop;
	coro_scope*scope;
	coro_fd*event;
	coro_task*waiter;
	coro_cleanup*cleanup;
	pid_t pid;
	coro_deadline deadline;
	int status,error;
	bool done;
	unsigned references;
};

static int send_request(int fd,const process_request*request,const int*fds,
	size_t count
){
	char control[CMSG_SPACE(4*sizeof(int))]={0};
	struct iovec io={
		.iov_base=(void*)request,
		.iov_len=offsetof(process_request,data)+request->length,
	};
	struct msghdr message={
		.msg_iov=&io,.msg_iovlen=1,.msg_control=control,
		.msg_controllen=sizeof(control),
	};
	struct cmsghdr*header=CMSG_FIRSTHDR(&message);
	header->cmsg_level=SOL_SOCKET;
	header->cmsg_type=SCM_RIGHTS;
	header->cmsg_len=CMSG_LEN(count*sizeof(int));
	message.msg_controllen=header->cmsg_len;
	memcpy(CMSG_DATA(header),fds,count*sizeof(int));
	return sendmsg(fd,&message,MSG_DONTWAIT|MSG_NOSIGNAL)<0?-1:0;
}

static int send_request_wait(int fd,const process_request*request,
	const int*fds,size_t count,coro_deadline deadline){
	for(;;){
		if(deadline!=CORO_NEVER&&coro_now()>=deadline)
			return __coro_fail(ETIMEDOUT);
		if(!send_request(fd,request,fds,count))return 0;
		if(errno==EINTR)continue;
		if(errno!=EAGAIN&&errno!=EWOULDBLOCK)return -1;
		coro_deadline retry=coro_now()+PROCESS_LAUNCHER_RETRY_NS;
		if(deadline!=CORO_NEVER&&retry>deadline)retry=deadline;
		if(coro_sleep_until(retry)<0)return -1;
	}
}

static void close_received(int*fds,size_t count){
	for(size_t i=0;i<count;i++)if(fds[i]>=0)close(fds[i]);
}

static int receive_request(int fd,process_request*request,int*fds,size_t*fd_count){
	char control[CMSG_SPACE(4*sizeof(int))]={0};
	struct iovec io={.iov_base=request,.iov_len=sizeof(*request)};
	struct msghdr message={
		.msg_iov=&io,.msg_iovlen=1,.msg_control=control,
		.msg_controllen=sizeof(control),
	};
	ssize_t got;
	do got=recvmsg(fd,&message,MSG_CMSG_CLOEXEC);while(got<0&&errno==EINTR);
	if(got<0)return -1;
	if(!got){errno=0;return 0;}
	*fd_count=0;
	if(message.msg_flags&MSG_CTRUNC){
		for(struct cmsghdr*header=CMSG_FIRSTHDR(&message);header;
		    header=CMSG_NXTHDR(&message,header)){
			if(header->cmsg_level!=SOL_SOCKET||header->cmsg_type!=SCM_RIGHTS)continue;
			size_t count=(header->cmsg_len-CMSG_LEN(0))/sizeof(int);
			if(count>4-*fd_count)count=4-*fd_count;
			memcpy(fds+*fd_count,CMSG_DATA(header),count*sizeof(int));
			*fd_count+=count;
		}
		close_received(fds,*fd_count),*fd_count=0;
		errno=EMSGSIZE;return -1;
	}
	for(struct cmsghdr*header=CMSG_FIRSTHDR(&message);header;
	    header=CMSG_NXTHDR(&message,header)){
		if(header->cmsg_level!=SOL_SOCKET||header->cmsg_type!=SCM_RIGHTS)continue;
		size_t count=(header->cmsg_len-CMSG_LEN(0))/sizeof(int);
		if(count>4-*fd_count){
			close_received(fds,*fd_count),*fd_count=0;
			for(size_t i=0;i<count;i++)close(((int*)CMSG_DATA(header))[i]);
			errno=EMSGSIZE;return -1;
		}
		memcpy(fds+*fd_count,CMSG_DATA(header),count*sizeof(int));
		*fd_count+=count;
	}
	if((size_t)got!=offsetof(process_request,data)+request->length||
	   request->length>PROCESS_DATA_MAX||!request->path_length||
	   request->path_length>request->length||
	   request->argc<1||request->argc>PROCESS_ARGS_MAX||
	   request->envc>PROCESS_ARGS_MAX){
		close_received(fds,*fd_count),*fd_count=0;
		errno=EPROTO;return -1;
	}
	return 1;
}

static int request_strings(const process_request*request,const char**path,
	char**argv,char**envp
){
	const char*at=(const char*)request->data;
	const char*end=at+request->length;
	unsigned count=request->argc+request->envc;
	if(at+request->path_length>=end||at[request->path_length]){errno=EPROTO;return -1;}
	*path=at,at+=request->path_length+1;
	for(unsigned i=0;i<count;i++){
		size_t length=request->lengths[i];
		if(at>=end||(size_t)(end-at)<=length||at[length]){errno=EPROTO;return -1;}
		if(i<request->argc)argv[i]=(char*)at;
		else envp[i-request->argc]=(char*)at;
		at+=length+1;
	}
	argv[request->argc]=NULL;
	if(request->envc)envp[request->envc]=NULL;
	return at==end?0:(errno=EPROTO,-1);
}

static int send_reply(int fd,const process_reply*reply){
	ssize_t sent;
	do sent=send(fd,reply,sizeof(*reply),MSG_DONTWAIT|MSG_NOSIGNAL);
	while(sent<0&&errno==EINTR);
	return sent==(ssize_t)sizeof(*reply)?0:-1;
}

static void process_worker(const process_request*request,int reply_fd,
	int input,int output,int error
){
	const char*path=NULL;
	char*argv[PROCESS_ARGS_MAX+1]={0},*envp[PROCESS_ARGS_MAX+1]={0};
	process_reply reply={0};
	pid_t pid,waited;
	int pidfd=-1,status=0;
	if(request_strings(request,&path,argv,envp)<0){
		reply.type=PROCESS_REPLY_ERROR,reply.error=errno;
		send_reply(reply_fd,&reply);
		return;
	}
	pid=fork();
	if(pid<0){
		reply.type=PROCESS_REPLY_ERROR,reply.error=errno;
		send_reply(reply_fd,&reply);
		return;
	}
	if(!pid){
		signal(SIGCHLD,SIG_DFL);
		if((request->controlling_terminal?setsid():setpgid(0,0))<0)_exit(126);
		if(input>=0&&dup2(input,STDIN_FILENO)<0)_exit(126);
		if(output>=0&&dup2(output,STDOUT_FILENO)<0)_exit(126);
		if(error>=0&&dup2(error,STDERR_FILENO)<0)_exit(126);
		if(request->controlling_terminal&&ioctl(STDIN_FILENO,TIOCSCTTY,0)<0)
			_exit(126);
		if(input>STDERR_FILENO)close(input);
		if(output>STDERR_FILENO)close(output);
		if(error>STDERR_FILENO)close(error);
		close(reply_fd);
		if(close_range(3,~0U,0)<0)_exit(126);
		execve(path,argv,request->envc?envp:environ);
		_exit(errno==ENOENT?127:126);
	}
	if(!request->controlling_terminal)(void)setpgid(pid,pid);
	if(input>=0)close(input);
	if(output>=0)close(output);
	if(error>=0)close(error);
	pidfd=pidfd_open(pid,0);
	if(pidfd<0){
		reply.type=PROCESS_REPLY_ERROR,reply.error=errno;
		send_reply(reply_fd,&reply);
		goto kill;
	}
	reply.type=PROCESS_REPLY_PID,reply.pid=pid;
	if(send_reply(reply_fd,&reply)<0)goto kill;
	for(;;){
		struct pollfd fds[2]={{.fd=reply_fd,.events=POLLIN|POLLHUP},
			{.fd=pidfd,.events=POLLIN}};
		int r;
		do r=poll(fds,2,-1);while(r<0&&errno==EINTR);
		if(r<0||(fds[0].revents&(POLLIN|POLLHUP|POLLERR)))break;
		if(fds[1].revents&(POLLIN|POLLHUP|POLLERR))break;
	}
kill:
	kill(-pid,SIGKILL);
	do waited=waitpid(pid,&status,0);while(waited<0&&errno==EINTR);
	reply.type=PROCESS_REPLY_EXIT;
	reply.status=waited==pid?status:0;
	reply.error=waited==pid?0:errno;
	send_reply(reply_fd,&reply);
	if(pidfd>=0)close(pidfd);
}

static void launcher_exit(int status){
	(void)status;
	_exit(0);
}

static void launcher_process(int control){
	signal(SIGCHLD,SIG_IGN);
	process_request*request=malloc(sizeof(*request));
	if(!request)_exit(1);
	for(;;){
		memset(request,0,sizeof(*request));
		int fds[4]={-1,-1,-1,-1};
		size_t fd_count=0;
		int received=receive_request(control,request,fds,&fd_count);
		if(received<=0)_exit(0);
		size_t need=1+(request->input?1:0)+(request->output?1:0)+
			(request->error?1:0);
		if(fd_count!=need){for(size_t i=0;i<fd_count;i++)close(fds[i]);continue;}
		pid_t worker=fork();
		if(!worker){
			signal(SIGCHLD,SIG_DFL);
			close(control);
			int at=1,input=-1,output=-1,error=-1;
			if(request->input)input=fds[at++];
			if(request->output)output=fds[at++];
			if(request->error)error=fds[at++];
			process_worker(request,fds[0],input,output,error);
			launcher_exit(0);
		}
		for(size_t i=0;i<fd_count;i++)close(fds[i]);
		if(worker<0)continue;
	}
}

int __coro_process_launcher_start(coro_loop*loop){
	coro_launcher*launcher;
	int pair[2],flags;
	if(loop->launcher)return 0;
	if(!__pthread_single_threaded())return __coro_fail(ENOTSUP);
	if(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,pair)<0)return -1;
	launcher=calloc(1,sizeof(*launcher));
	if(!launcher){int error=errno;close(pair[0]);close(pair[1]);return __coro_fail(error);}
	launcher->pid=fork();
	if(launcher->pid<0){
		int error=errno;close(pair[0]);close(pair[1]);free(launcher);
		return __coro_fail(error);
	}
	if(!launcher->pid){
		close(pair[0]);
		launcher_process(pair[1]);
		_exit(0);
	}
	close(pair[1]);
	flags=fcntl(pair[0],F_GETFL);
	if(flags<0||fcntl(pair[0],F_SETFL,flags|O_NONBLOCK)<0){
		int error=errno;close(pair[0]);kill(launcher->pid,SIGKILL);
		while(waitpid(launcher->pid,NULL,0)<0&&errno==EINTR);
		free(launcher);return __coro_fail(error);
	}
	launcher->control=pair[0],loop->launcher=launcher;
	return 0;
}

void __coro_process_launcher_stop(coro_loop*loop){
	coro_launcher*launcher=loop->launcher;
	if(!launcher)return;
	loop->launcher=NULL;
	close(launcher->control);
	while(waitpid(launcher->pid,NULL,0)<0&&errno==EINTR);
	free(launcher);
}

static int build_request(const coro_process_options*opts,process_request*request){
	char*at=(char*)request->data;
	char*end=at+sizeof(request->data);
	char*const*argv=opts->argv, *const*envp=opts->envp;
	size_t path_length=strnlen(opts->path,sizeof(request->data));
	if(!path_length||path_length==sizeof(request->data)||path_length>=end-at)
		return __coro_fail(EINVAL);
	memcpy(at,opts->path,path_length+1);
	request->path_length=(uint16_t)path_length;
	at+=path_length+1;
	for(unsigned i=0;i<PROCESS_ARGS_MAX+1;i++){
		if(!argv[i]){
			if(!i)return __coro_fail(EINVAL);
			request->argc=(uint8_t)i;
			break;
		}
		if(i==PROCESS_ARGS_MAX)return __coro_fail(E2BIG);
		size_t length=strnlen(argv[i],(size_t)(end-at));
		if(length>=(size_t)(end-at))return __coro_fail(E2BIG);
		memcpy(at,argv[i],length+1);
		request->lengths[i]=(uint16_t)length;
		at+=length+1;
	}
	for(unsigned i=0;envp&&i<PROCESS_ARGS_MAX+1;i++){
		if(!envp[i]){
			request->envc=(uint8_t)i;
			break;
		}
		if(i==PROCESS_ARGS_MAX)return __coro_fail(E2BIG);
		size_t length=strnlen(envp[i],(size_t)(end-at));
		if(length>=(size_t)(end-at))return __coro_fail(E2BIG);
		memcpy(at,envp[i],length+1);
		request->lengths[request->argc+i]=(uint16_t)length;
		at+=length+1;
	}
	request->length=(uint32_t)(at-(char*)request->data);
	request->input=opts->input>=0,request->output=opts->output>=0;
	request->error=opts->error>=0;
	request->controlling_terminal=opts->controlling_terminal;
	return 0;
}

static int receive_packet(coro_fd*event,process_reply*reply,coro_deadline deadline){
	ssize_t got=coro_read(event,reply,sizeof(*reply),deadline);
	if(got<0)return -1;
	if(got!=(ssize_t)sizeof(*reply))return __coro_fail(EPROTO);
	return 0;
}

static void process_free(void*arg){
	coro_process*p=arg;
	if(!--p->references)free(p);
}

static void unlink_wait(coro_task*t){
	coro_process*p=t->wait_object;
	if(p->waiter==t)p->waiter=NULL;
}

static int reaper(void*arg){
	coro_process*p=arg;
	coro_task*t=__coro_loop()->current;
	process_reply reply;
	int error=0;
	if(coro_fd_take(p->event)<0)return -errno;
	unsigned ready;
	if(coro_wait_fd(p->event,EPOLLIN,p->deadline,&ready)<0){
		error=errno;
		char command=1;
		(void)send(coro_fd_number(p->event),&command,1,MSG_DONTWAIT|MSG_NOSIGNAL);
		t->shield++;
		if(receive_packet(p->event,&reply,CORO_NEVER)<0)error=errno;
		t->shield--;
	}else{
		if(receive_packet(p->event,&reply,CORO_NEVER)<0)error=errno;
	}
	if(!error&&reply.type!=PROCESS_REPLY_EXIT)error=reply.error?:EPROTO;
	if(!error){p->status=reply.status;p->error=reply.error;}
	else p->error=error;
	coro_fd_close(p->event);
	p->event=NULL,p->done=true;
	if(p->waiter)__coro_wake(p->waiter,0);
	return 0;
}

int coro_process_spawn(const coro_process_options*opts,coro_process**out){
	coro_loop*l=__coro_loop();
	if(!l||!l->current||!opts||!opts->path||!opts->argv||!out)
		return __coro_fail(EINVAL);
	if(!l->launcher)return __coro_fail(ENOTSUP);
	if(coro_checkpoint()<0)return -1;
	if(opts->input< -1||opts->output< -1||opts->error< -1)return __coro_fail(EINVAL);
	if(__coro_deadline(opts->deadline)<=coro_now())return __coro_fail(ETIMEDOUT);
	process_request*request=calloc(1,sizeof(*request));
	if(!request)return -1;
	if(build_request(opts,request)<0){int error=errno;free(request);return __coro_fail(error);}
	int pair[2]={-1,-1};
	if(socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,pair)<0){int error=errno;free(request);return __coro_fail(error);}
	coro_process*p=calloc(1,sizeof(*p));
	if(!p){int error=errno;close(pair[0]);close(pair[1]);free(request);return __coro_fail(error);}
	p->loop=l,p->deadline=__coro_deadline(opts->deadline),p->references=1;
	if(coro_fd_adopt(pair[0],&p->event)<0){int error=errno;close(pair[1]);free(p);free(request);return __coro_fail(error);}
	int fds[4]={pair[1],-1,-1,-1};
	size_t count=1;
	if(opts->input>=0)fds[count++]=opts->input;
	if(opts->output>=0)fds[count++]=opts->output;
	if(opts->error>=0)fds[count++]=opts->error;
	coro_task*current=l->current;
	int sent=send_request_wait(l->launcher->control,request,fds,count,p->deadline);
	if(sent<0){int error=errno;close(pair[1]);coro_fd_close(p->event);free(p);free(request);return __coro_fail(error);}
	close(pair[1]);
	free(request);
	process_reply reply;
	current->shield++;
	if(receive_packet(p->event,&reply,opts->deadline)<0){
		int error=errno;current->shield--;coro_fd_close(p->event);free(p);
		return __coro_fail(error);
	}
	if(reply.type!=PROCESS_REPLY_PID){
		int error=reply.error?:EPROTO;current->shield--;coro_fd_close(p->event);
		free(p);return __coro_fail(error);
	}
	p->pid=reply.pid;
	if(coro_cleanup_push(process_free,p,&p->cleanup)<0){
		int error=errno;current->shield--;coro_fd_close(p->event);free(p);
		return __coro_fail(error);
	}
	p->scope=coro_scope_open(CORO_NEVER);
	if(!p->scope){
		int error=errno;current->shield--;coro_fd_close(p->event);
		__coro_cleanup_remove(p->cleanup);free(p);return __coro_fail(error);
	}
	coro_options options={.name="process reaper",.run_cancelled=1};
	if(__coro_spawn(p->scope,&options,reaper,p,NULL)<0){
		int error=errno;current->shield--;coro_fd_close(p->event);
		coro_scope_close(p->scope);__coro_cleanup_remove(p->cleanup);free(p);
		return __coro_fail(error);
	}
	current->shield--;
	*out=p;
	return 0;
}

int coro_process_wait(coro_process*p,coro_deadline deadline,int*status){
	coro_loop*l=__coro_loop();
	if(!p||p->loop!=l||!l->current||!status)return __coro_fail(EINVAL);
	if(p->waiter)return __coro_fail(EBUSY);
	p->references++;
	if(!p->done){
		p->waiter=l->current;
		l->current->wait_object=p,l->current->unlink=unlink_wait;
		int r=__coro_suspend(CORO_WAIT_QUEUE,__coro_deadline(deadline)),error=errno;
		if(l->current->unlink)__coro_unlink(l->current,r<0?error:0);
		if(r<0){process_free(p);return __coro_fail(error);}
	}
	*status=p->status;
	int error=p->error;
	process_free(p);
	return error?__coro_fail(error):0;
}

int coro_process_close(coro_process*p){
	coro_loop*l=__coro_loop();
	if(!p||p->loop!=l||!l->current||p->scope->owner!=l->current)return __coro_fail(EINVAL);
	coro_scope_cancel(p->scope);
	l->current->shield++;
	int r=coro_scope_close(p->scope),error=errno;
	l->current->shield--;
	__coro_cleanup_remove(p->cleanup);
	process_free(p);
	return r<0?__coro_fail(error):0;
}
