/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<coro-process.h>
#include<coro-file.h>
#include<sys/pidfd.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<fcntl.h>
#include<poll.h>
#include<pthread.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define PROCESS_TEST_ARGS_MAX 16

static char*quick[]={"coro-selftest","--child-exit",NULL};
static char*slow[]={"coro-selftest","--child-sleep",NULL};
static unsigned spawned;
static int source,replacement;
static coro_fd*sender,*receiver;
static unsigned sent;
static unsigned jobs_finished;

static volatile int holder_started,holder_stop;

static void*thread_holder(void*arg){
	(void)arg;
	__atomic_store_n(&holder_started,1,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&holder_stop,__ATOMIC_ACQUIRE))usleep(1000);
	return NULL;
}

static int file_job(void*arg){
	(void)arg;
	unsigned char buffer[1024];
	ssize_t n=coro_pread(source,buffer,sizeof(buffer),0,CORO_NEVER);
	if(n<0&&errno!=EAGAIN&&errno!=ECANCELED)return -errno;
	if(n>=0&&n!=(ssize_t)sizeof(buffer))return -EIO;
	jobs_finished++;
	return 0;
}

static coro_process_options options(char*const*argv){
	return (coro_process_options){.path="/bin/coro-selftest",.argv=argv,
		.input=-1,.output=-1,.error=-1,.deadline=CORO_NEVER};
}

static unsigned concurrent_finished,concurrent_failed;

static int concurrent_process(void*arg){
	unsigned index=(uintptr_t)arg;
	char name[32];
	char*argv[]={"coro-selftest","--child-exit",name,NULL};
	snprintf(name,sizeof(name),"worker-%u",index);
	coro_process*p;
	coro_process_options opts=options(argv);
	int status;
	int error=0;
	if(coro_process_spawn(&opts,&p)<0)error=errno;
	else if(coro_process_wait(p,CORO_NEVER,&status)<0)error=errno;
	else if(!WIFEXITED(status)||WEXITSTATUS(status)!=23)error=EIO;
	else if(coro_process_close(p)<0)error=errno;
	if(error){
		static unsigned reported;
		if(!reported++)printf("coro process worker %u failed: %s\n",
			index,strerror(error));
		concurrent_failed++;
		return -error;
	}
	concurrent_finished++;
	return 0;
}

static int concurrent_processes(void){
	coro_scope*s=coro_scope_open(CORO_NEVER);
	if(!s)return -errno;
	for(unsigned i=0;i<128;i++)
		if(coro_spawn(s,NULL,concurrent_process,(void*)(uintptr_t)i,NULL)<0)
			return -errno;
	int r=coro_scope_join(s),error=errno;
	if(coro_scope_close(s)<0&&!error)error=errno;
	printf("coro process concurrency: %u/128 finished, %u failed\n",
		concurrent_finished,concurrent_failed);
	if(r<0||concurrent_finished!=128||concurrent_failed)
		return errno=error?:EIO,-1;
	return 0;
}

static int cancelled_process(void*arg){
	(void)arg;
	coro_process*p;
	coro_process_options opts=options(slow);
	if(coro_process_spawn(&opts,&p)<0)return -errno;
	spawned++;
	if(coro_sleep_until(coro_now()+10000000000ULL)>=0||errno!=ECANCELED)return -EIO;
	return 0;
}

static int processes(void){
	char argument_data[PROCESS_TEST_ARGS_MAX][16];
	char environment_data[PROCESS_TEST_ARGS_MAX][24];
	char*arguments[PROCESS_TEST_ARGS_MAX+1]={0};
	char*environment[PROCESS_TEST_ARGS_MAX+1]={0};
	coro_process*p[32];
	coro_process_options opts=options(quick);
	for(unsigned i=0;i<PROCESS_TEST_ARGS_MAX;i++){
		snprintf(argument_data[i],sizeof(argument_data[i]),"argument-%u",i);
		snprintf(environment_data[i],sizeof(environment_data[i]),
			"CORO_TEST_%u=value",i);
		arguments[i]=argument_data[i];
		environment[i]=environment_data[i];
	}
	arguments[0]=(char*)"coro-selftest";
	arguments[1]=(char*)"--child-exit";
	opts=(coro_process_options){.path="/bin/coro-selftest",
		.argv=arguments,.envp=environment,.input=-1,.output=-1,.error=-1,
		.deadline=CORO_NEVER};
	int status;
	if(coro_process_spawn(&opts,&p[0])<0||
	   coro_process_wait(p[0],CORO_NEVER,&status)<0||
	   !WIFEXITED(status)||WEXITSTATUS(status)!=23||
	   coro_process_close(p[0])<0){
		printf("FAIL: process argument/environment boundary: %s\n",
			strerror(errno));
		return -EIO;
	}
	opts=options(quick);
	for(unsigned i=0;i<32;i++)if(coro_process_spawn(&opts,&p[i])<0)return -errno;
	for(unsigned i=0;i<32;i++){
		if(coro_process_wait(p[i],CORO_NEVER,&status)<0||!WIFEXITED(status)||WEXITSTATUS(status)!=23)return -EIO;
		if(coro_process_close(p[i])<0)return -errno;
	}
	opts=options(slow);
	if(coro_process_spawn(&opts,&p[0])<0)return -errno;
	if(coro_process_wait(p[0],coro_now()+10000000,&status)>=0||
	   errno!=ETIMEDOUT)return -EIO;
	if(coro_process_close(p[0])<0)return -errno;
	coro_scope*s=coro_scope_open(CORO_NEVER);
	spawned=0;
	if(!s||coro_spawn(s,NULL,cancelled_process,NULL,NULL)<0)return -errno;
	while(!spawned)if(coro_yield()<0)return -errno;
	coro_scope_cancel(s);
	if(coro_scope_join(s)<0||coro_scope_close(s)<0)return -errno;
	pid_t reaped=waitpid(-1,&status,WNOHANG);
	if(reaped>0||(reaped<0&&errno!=ECHILD))return -EIO;
	return 0;
}

static int background_group(void){
	int pipe[2],status;
	if(pipe2(pipe,O_CLOEXEC|O_NONBLOCK)<0)return -errno;
	coro_fd*input;
	if(coro_fd_adopt(pipe[0],&input)<0)return -errno;
	char*args[]={"coro-selftest","--child-background",NULL};
	coro_process_options opts=options(args);
	opts.output=pipe[1];
	coro_process*p;
	if(coro_process_spawn(&opts,&p)<0)return -errno;
	close(pipe[1]);
	char text[32];
	size_t length=0;
	while(length<sizeof(text)-1){
		if(coro_read(input,text+length,1,CORO_NEVER)!=1)return -EIO;
		if(text[length++]=='\n')break;
	}
	text[length]=0;
	pid_t descendant=(pid_t)strtol(text,NULL,10);
	if(descendant<=0||coro_process_wait(p,CORO_NEVER,&status)<0||
		!WIFEXITED(status)||WEXITSTATUS(status)!=23||coro_process_close(p)<0)return -EIO;
	coro_fd_close(input);
	test_wait_loop_state("coroutine descendant exits after process-group kill",
		"pid=%d exited=0",descendant){
		pid_t r=waitpid(descendant,&status,WNOHANG);
		if(r==descendant)return WIFSIGNALED(status)&&WTERMSIG(status)==SIGKILL?0:-EIO;
		if(r<0&&errno==ECHILD&&kill(descendant,0)<0&&errno==ESRCH)return 0;
		if(coro_sleep_until(coro_now()+1000000)<0)return -errno;
	}
}

static int receive_file(void*arg){
	(void)arg;
	unsigned count=0;
	unsigned char buffer[1024];
	while(count<100000){
		ssize_t n=coro_read(receiver,buffer,sizeof(buffer),CORO_NEVER);
		if(n<=0)return -EIO;
		for(ssize_t i=0;i<n;i++)if(buffer[i]!=(unsigned char)(count+(unsigned)i))return -EIO;
		count+=(unsigned)n;
		if(source>=0){
			close(source),source=-1;
			replacement=memfd_create("replacement",MFD_CLOEXEC);
			if(replacement<0)return -errno;
		}
	}
	sent=count;
	return 0;
}

static int send_closed(void*arg){
	(void)arg;
	spawned=1;
	off_t offset=0;
	size_t count=0;
	if(coro_sendfile(sender,source,&offset,4096,CORO_NEVER,&count)>=0||errno!=EBADF)return -EIO;
	return 0;
}

static int files(void){
	unsigned char buffer[1024];
	if((source=open("/tmp/coro-file",O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0)return -errno;
	for(unsigned offset=0;offset<100000;){
		size_t count=100000-offset;
		if(count>sizeof(buffer))count=sizeof(buffer);
		for(size_t i=0;i<count;i++)buffer[i]=(unsigned char)(offset+i);
		if(write(source,buffer,count)!=(ssize_t)count)return -EIO;
		offset+=(unsigned)count;
	}
	if(coro_pread(source,buffer,sizeof(buffer),123,CORO_NEVER)!=(ssize_t)sizeof(buffer))return -errno;
	for(unsigned i=0;i<sizeof(buffer);i++)if(buffer[i]!=(unsigned char)(123+i))return -EIO;
	coro_scope*jobs=coro_scope_open(CORO_NEVER);
	jobs_finished=0;
	coro_options job_options={.run_cancelled=1};
	if(!jobs)return -errno;
	for(unsigned i=0;i<32;i++)if(coro_spawn(jobs,&job_options,file_job,NULL,NULL)<0)return -errno;
	if(coro_yield()<0)return -errno;
	coro_scope_cancel(jobs);
	if(coro_scope_join(jobs)<0||jobs_finished!=32||coro_scope_close(jobs)<0)return -EIO;
	int pair[2];
	if(socketpair(AF_UNIX,SOCK_STREAM,0,pair)<0||coro_fd_adopt(pair[0],&sender)<0||
		coro_fd_adopt(pair[1],&receiver)<0)return -errno;
	coro_scope*s=coro_scope_open(CORO_NEVER);
	if(!s||coro_spawn(s,NULL,receive_file,NULL,NULL)<0)return -errno;
	off_t offset=0;
	size_t count=0;
	replacement=-1,sent=0;
	if(coro_sendfile(sender,source,&offset,100000,CORO_NEVER,&count)<0||count!=100000||offset!=100000)return -EIO;
	if(coro_scope_join(s)<0||sent!=100000||coro_scope_close(s)<0)return -EIO;
	coro_fd_close(sender);coro_fd_close(receiver);
	if(source>=0)close(source);
	unlink("/tmp/coro-file");
	if(replacement>=0)close(replacement);
	struct addrinfo hints={.ai_family=AF_INET,.ai_socktype=SOCK_STREAM},*addresses=NULL;
	int resolver_error=0;
	if(coro_resolve("127.0.0.1","80",&hints,&addresses,&resolver_error,CORO_NEVER)<0||
		resolver_error||!addresses||addresses->ai_family!=AF_INET)return -EIO;
	struct sockaddr_in numeric={.sin_family=AF_INET,.sin_port=htons(80),
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	char host[32],service[NI_MAXSERV];
	if(coro_nameinfo((struct sockaddr*)&numeric,sizeof(numeric),host,sizeof(host),
	   service,sizeof(service),NI_NUMERICHOST|NI_NUMERICSERV,&resolver_error,
	   CORO_NEVER)<0||resolver_error||strcmp(host,"127.0.0.1")||
	   strcmp(service,"80"))return -EIO;
	char small[4];
	if(coro_nameinfo((struct sockaddr*)&numeric,sizeof(numeric),small,sizeof(small),
	   NULL,0,NI_NUMERICHOST,&resolver_error,CORO_NEVER)<0||
	   resolver_error!=EAI_OVERFLOW)return -EIO;
	if(coro_nameinfo((struct sockaddr*)&numeric,sizeof(numeric),host,sizeof(host),
	   NULL,0,NI_NUMERICHOST,&resolver_error,coro_now()-1)>=0||
	   errno!=ETIMEDOUT)return -EIO;
	freeaddrinfo(addresses);
	coro_process*p;
	coro_process_options opts=options(quick);
	int process_status;
	if(coro_process_spawn(&opts,&p)<0||
	   coro_process_wait(p,CORO_NEVER,&process_status)<0||
	   !WIFEXITED(process_status)||WEXITSTATUS(process_status)!=23||
	   coro_process_close(p)<0)return -EIO;
	if((source=open("/tmp/close-race",O_RDWR|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0)return -errno;
	if(write(source,buffer,sizeof(buffer))!=(ssize_t)sizeof(buffer))return -EIO;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,pair)<0||coro_fd_adopt(pair[0],&sender)<0)return -errno;
	s=coro_scope_open(CORO_NEVER);
	spawned=0;
	if(!s||coro_spawn(s,NULL,send_closed,NULL,NULL)<0)return -errno;
	while(!spawned)if(coro_yield()<0)return -errno;
	coro_fd_close(sender);
	if(coro_scope_join(s)<0||coro_scope_close(s)<0)return -errno;
	close(pair[1]);close(source);
	unlink("/tmp/close-race");
	return 0;
}

static int root(void*arg){
	(void)arg;
	char*args[]={"coro-selftest","--child-fd-clean",NULL};
	coro_process_options opts=options(args);
	coro_process*process;
	int status;
	if(coro_process_spawn(&opts,&process)<0||
	   coro_process_wait(process,CORO_NEVER,&status)<0||
	   !WIFEXITED(status)||WEXITSTATUS(status)!=23||
	   coro_process_close(process)<0){
		printf("FAIL: process exec inherited a nonstandard descriptor\n");
		return -EIO;
	}
	int r=processes();
	if(r){printf("coro process stage error %d\n",r);return r;}
	r=concurrent_processes();
	if(r){printf("coro process concurrency stage error %d\n",r);return r;}
	r=background_group();
	if(r){printf("coro process group stage error %d\n",r);return r;}
#if !defined(__riscv)
	r=files();
#else
	(void)files;
#endif
	if(r)printf("coro file stage error %d\n",r);
	return r;
}

static int pidfd_identity(void){
	pid_t child=fork();
	if(child<0)return -1;
	if(!child)_exit(7);
	usleep(10000);
	int fd=pidfd_open(child,0),status;
	if(fd<0)return -1;
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status)!=7)return -1;
	struct pollfd event={.fd=fd,.events=POLLIN};
	if(poll(&event,1,0)!=1||!(event.revents&POLLIN))return -1;
	if(pidfd_send_signal(fd,SIGKILL,NULL,0)>=0||errno!=ESRCH)return -1;
	child=fork();
	if(child<0)return -1;
	if(!child){sleep(100);_exit(0);}
	int r=pidfd_send_signal(fd,SIGKILL,NULL,0),error=errno;
	if(kill(child,0)<0)return -1;
	kill(child,SIGKILL);
	if(waitpid(child,&status,0)!=child||r>=0||error!=ESRCH)return -1;
	close(fd);
	return 0;
}

int coro_process_file_test(void){
	coro_config config={.processes=true};
	int inherited=open("/dev/null",O_RDONLY);
	if(inherited<0)return 1;
	pthread_t holder;
	int r=pthread_create(&holder,NULL,thread_holder,NULL);
	if(r){
		printf("FAIL: process test thread setup: %s\n",strerror(r));
		return 1;
	}
	while(!r&&!__atomic_load_n(&holder_started,__ATOMIC_ACQUIRE))usleep(1000);
	if(!r){
		int refused=coro_run(&config,root,NULL);
		int refused_error=errno;
		__atomic_store_n(&holder_stop,1,__ATOMIC_RELEASE);
		r=pthread_join(holder,NULL);
		if(refused>=0||refused_error!=ENOTSUP)r=EIO;
	}
	if(!r){
		r=pidfd_identity();
		if(r)printf("FAIL: pidfd identity check: %s\n",strerror(errno));
	}
	if(!r){
		r=coro_run(&config,root,NULL);
		if(r)printf("FAIL: process coroutine run: %s\n",strerror(errno));
	}
	printf("coro process/file: %s (%d)\n",r?"FAIL":"PASS",r?errno:0);
	close(inherited);
	return r!=0;
}
