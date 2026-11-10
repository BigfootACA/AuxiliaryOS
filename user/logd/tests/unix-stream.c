/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<stdbool.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<pthread.h>
#include<signal.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/socket.h>
#include<sys/wait.h>

extern void logd_test_unix(void(*check)(bool,const char*));

static ssize_t receive(int fd,char*data,size_t size,struct ucred*who,unsigned*rights,int flags){
	union{
		struct cmsghdr align;
		char data[CMSG_SPACE(sizeof(struct ucred))+CMSG_SPACE(sizeof(int))];
	}control;
	struct iovec iov={.iov_base=data,.iov_len=size};
	struct msghdr m={.msg_iov=&iov,.msg_iovlen=1,.msg_control=&control,.msg_controllen=sizeof(control)};
	ssize_t n=recvmsg(fd,&m,flags|MSG_CMSG_CLOEXEC);
	*who=(struct ucred){.pid=-1};
	if(n<=0)return n;
	for(struct cmsghdr*c=CMSG_FIRSTHDR(&m);c;c=CMSG_NXTHDR(&m,c)){
		if(c->cmsg_level!=SOL_SOCKET)continue;
		if(c->cmsg_type==SCM_CREDENTIALS&&c->cmsg_len==CMSG_LEN(sizeof(*who)))
			memcpy(who,CMSG_DATA(c),sizeof(*who));
		if(c->cmsg_type==SCM_RIGHTS&&c->cmsg_len==CMSG_LEN(sizeof(int))){
			int passed;
			memcpy(&passed,CMSG_DATA(c),sizeof(passed));
			close(passed);
			(*rights)++;
		}
	}
	if(m.msg_flags&MSG_CTRUNC)who->pid=-1;
	return n;
}

static void partial(void(*check)(bool,const char*)){
	int pair[2],one=1,fd=-1;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0){check(false,"create credential stream");return;}
	bool ok=setsockopt(pair[0],SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))==0;
	union{
		struct cmsghdr align;
		char data[CMSG_SPACE(sizeof(int))];
	}control={0};
	struct iovec iov={.iov_base=(void*)"abcdef",.iov_len=6};
	struct msghdr m={.msg_iov=&iov,.msg_iovlen=1,.msg_control=&control,.msg_controllen=sizeof(control)};
	struct cmsghdr*c=CMSG_FIRSTHDR(&m);
	fd=open("/dev/null",O_RDONLY|O_CLOEXEC);
	c->cmsg_level=SOL_SOCKET,c->cmsg_type=SCM_RIGHTS,c->cmsg_len=CMSG_LEN(sizeof(fd));
	memcpy(CMSG_DATA(c),&fd,sizeof(fd));
	ok=ok&&fd>=0&&sendmsg(pair[1],&m,0)==6;
	struct ucred who;
	unsigned rights=0;
	char data[8];
	if(ok){
		ok=receive(pair[0],data,2,&who,&rights,MSG_DONTWAIT)==2&&
			!memcmp(data,"ab",2)&&who.pid==getpid()&&who.uid==getuid()&&who.gid==getgid();
		check(receive(pair[0],data,2,&who,&rights,MSG_DONTWAIT|MSG_PEEK)==2&&
			!memcmp(data,"cd",2)&&who.pid==getpid()&&rights==1,
			"peeking a partially consumed packet repeats credentials without repeating rights");
		ok=receive(pair[0],data,2,&who,&rights,MSG_DONTWAIT)==2&&
			!memcmp(data,"cd",2)&&who.pid==getpid()&&who.uid==getuid()&&who.gid==getgid()&&ok;
		ok=receive(pair[0],data,sizeof(data),&who,&rights,MSG_DONTWAIT)==2&&
			!memcmp(data,"ef",2)&&who.pid==getpid()&&who.uid==getuid()&&who.gid==getgid()&&ok;
	}
	check(ok,"every partial stream read repeats the writer credentials");
	check(rights==1,"partial stream reads deliver SCM_RIGHTS exactly once");
	if(fd>=0)close(fd);
	close(pair[0]),close(pair[1]);
}

static void*thread_send(void*opaque){
	int fd=*(int*)opaque;
	return (void*)(intptr_t)(write(fd,"thread",6)!=6);
}

static void threaded(void(*check)(bool,const char*)){
	int pair[2],one=1;
	pthread_t thread;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0){check(false,"create threaded stream");return;}
	bool ok=setsockopt(pair[0],SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))==0;
	if(ok&&pthread_create(&thread,NULL,thread_send,&pair[1])==0){
		void*result;
		struct ucred who;
		unsigned rights=0;
		char data[8];
		ok=pthread_join(thread,&result)==0&&!result;
		ok=receive(pair[0],data,sizeof(data),&who,&rights,MSG_DONTWAIT)==6&&
			who.pid==getpid()&&who.uid==getuid()&&who.gid==getgid()&&ok;
	}else ok=false;
	check(ok,"threaded stream credentials identify the writer process");
	close(pair[0]),close(pair[1]);
}

static void grouped(void(*check)(bool,const char*)){
	int pair[2],one=1,status;
	struct ucred who;
	unsigned rights=0;
	char data[16];
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0){check(false,"create grouped stream");return;}
	bool ok=setsockopt(pair[0],SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))==0&&
		write(pair[1],"one",3)==3&&write(pair[1],"two",3)==3;
	check(ok&&receive(pair[0],data,sizeof(data),&who,&rights,MSG_DONTWAIT)==6&&
		!memcmp(data,"onetwo",6)&&who.pid==getpid(),
		"one credential stream recv combines two writes from the same process");
	ok=write(pair[1],"parent",6)==6;
	pid_t child=fork();
	if(!child)_exit(write(pair[1],"child",5)==5?0:1);
	ok=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status)&&ok;
	check(ok&&receive(pair[0],data,sizeof(data),&who,&rights,MSG_DONTWAIT)==6&&
		!memcmp(data,"parent",6)&&who.pid==getpid()&&
		receive(pair[0],data,sizeof(data),&who,&rights,MSG_DONTWAIT)==5&&
		!memcmp(data,"child",5)&&who.pid==child,
		"credential stream recv stops when the sending process changes");
	close(pair[0]),close(pair[1]);
}

static void bounded(void(*check)(bool,const char*)){
	int pair[2],one=1;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0,pair)<0){check(false,"create nonblocking stream");return;}
	bool ok=setsockopt(pair[0],SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))==0;
	struct ucred who;
	unsigned rights=0;
	char data[1024]={0};
	check(receive(pair[0],data,sizeof(data),&who,&rights,0)<0&&errno==EAGAIN,"empty service sockets are nonblocking");
	size_t queued=0,drained=0;
	ssize_t n;
	while(queued<1024*1024&&(n=write(pair[1],data,sizeof(data)))>0)queued+=n;
	check(queued>0&&queued<1024*1024&&errno==EAGAIN,"service sockets bound queued bytes and apply backpressure");
	close(pair[1]);
	while((n=receive(pair[0],data,sizeof(data),&who,&rights,0))>0){
		if(who.pid!=getpid())ok=false;
		drained+=n;
	}
	check(ok&&drained==queued&&!n,"socket EOF follows buffered data from the last writer");
	close(pair[0]);
}

static void interleaved(void(*check)(bool,const char*),bool large){
	const size_t amount=large?192U*1024U:1024;
	int pair[2],gate[2],one=1;
	pid_t children[2]={-1,-1};
	size_t counts[2]={0};
	bool ok=true,exited=true;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0){check(false,"create shared writer stream");return;}
	if(pipe2(gate,O_CLOEXEC)<0){close(pair[0]),close(pair[1]);check(false,"create writer barrier");return;}
	ok=setsockopt(pair[0],SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))==0;
	for(unsigned i=0;ok&&i<2;i++){
		children[i]=fork();
		if(!children[i]){
			char start,*data=malloc(amount);
			close(pair[0]),close(gate[1]);
			if(!data||setgid(1000+i)<0||setuid(1000+i)<0||read(gate[0],&start,1)!=1)_exit(1);
			memset(data,'A'+i,amount);
			if(large){if(write(pair[1],data,amount)!=(ssize_t)amount)_exit(2);}
			else for(size_t j=0;j<amount;j++)if(write(pair[1],data+j,1)!=1)_exit(3);
			close(pair[1]);
			_exit(0);
		}
		if(children[i]<0)ok=false;
	}
	close(pair[1]),close(gate[0]);
	if(ok&&write(gate[1],"go",2)!=2)ok=false;
	close(gate[1]);
	test_wait_while(ok){
		struct pollfd p={.fd=pair[0],.events=POLLIN};
		struct ucred who;
		unsigned rights=0;
		char data[257];
		if(test_wait_poll(&p,1,-1)<=0){ok=false;break;}
		ssize_t n=receive(pair[0],data,sizeof(data),&who,&rights,MSG_DONTWAIT|MSG_WAITALL);
		if(!n)break;
		if(n<0){if(errno==EAGAIN||errno==EINTR)continue;ok=false;break;}
		unsigned i=who.pid==children[0]?0:1;
		if(who.pid!=children[i]||who.uid!=1000+i||who.gid!=1000+i||rights){ok=false;break;}
		for(ssize_t j=0;j<n;j++)if(data[j]!='A'+(int)i)ok=false;
		counts[i]+=(size_t)n;
	}
	close(pair[0]);
	for(unsigned i=0;i<2;i++)if(children[i]>0){
		int status;
		if(!ok)kill(children[i],SIGKILL);
		if(waitpid(children[i],&status,0)!=children[i]||!WIFEXITED(status)||WEXITSTATUS(status))exited=false;
	}else exited=false;
	check(ok&&exited&&counts[0]==amount&&counts[1]==amount,large?
		"writes larger than the socket buffer retain each forked writer's credentials on every fragment":
		"interleaved writes on a shared stream never mix different writers in one recvmsg");
}

void logd_test_unix(void(*check)(bool,const char*)){
	partial(check);
	threaded(check);
	grouped(check);
	bounded(check);
	interleaved(check,false);
	interleaved(check,true);
}
