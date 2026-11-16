/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<coro.h>
#include<fcntl.h>
#include<netinet/in.h>
#include<poll.h>
#include<signal.h>
#include<stdlib.h>
#include<sys/wait.h>
#include<unistd.h>
#include"tests.h"

#define TELNET_TEST_CLIENTS 128

typedef struct telnet_marker{
	int fd;
	char text[24];
	size_t length,matched;
	bool done,failed;
}telnet_marker;

static struct test_result *listener_result;

static int master_cleanup_root(void*arg){
	struct test_result*r=arg;
	coro_fd*owned[4]={0};
	int pair[2],master=-1,replacement=-1,remaining=-1,result=-1,error=0;
	if(pipe2(pair,O_CLOEXEC)<0)return -errno;
	for(unsigned i=0;i<sizeof(owned)/sizeof(owned[0]);i++){
		int fd=fcntl(pair[0],F_DUPFD_CLOEXEC,0);
		if(fd<0){error=errno;goto done;}
		if(coro_fd_adopt(fd,&owned[i])<0){error=errno;close(fd);goto done;}
	}
	if((master=fcntl(pair[0],F_DUPFD_CLOEXEC,0))<0){error=errno;goto done;}
	result=telnetd_test_master_cleanup(master,pair[1],&replacement,&remaining);
	error=errno;
	bool alive=replacement>=0&&fcntl(replacement,F_GETFD)>=0;
	test_check(r,result<0&&error==EAGAIN&&remaining==-1&&
		replacement==master&&alive,
		"failed pty adoption leaves a reused descriptor open during cleanup");
	if(alive)close(replacement);
	error=0;
done:
	for(unsigned i=0;i<sizeof(owned)/sizeof(owned[0]);i++)
		if(owned[i])coro_fd_close(owned[i]);
	close(pair[0]);close(pair[1]);
	return error?-error:0;
}

static int connect_client(uint16_t port){
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=htons(port)};
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	if(fd<0)return -1;
	if(connect(fd,(struct sockaddr*)&address,sizeof(address))<0){
		close(fd);return -1;
	}
	return fd;
}

static int connect_retry(uint16_t port){
	test_wait_loop_state("telnet client connects to its listener","port=%u connected=0",(unsigned)port){
		int fd=connect_client(port);
		if(fd>=0)return fd;
		usleep(10000);
	}
}

static int send_marker(int fd,const char*text,size_t length){
	size_t done=0;
	while(done<length){
		ssize_t sent=send(fd,text+done,length-done,MSG_NOSIGNAL);
		if(sent<0&&errno==EINTR)continue;
		if(sent<=0)return -1;
		done+=(size_t)sent;
	}
	return 0;
}

static unsigned markers_pending(const telnet_marker*markers,unsigned count,
	unsigned*first,size_t*matched){
	unsigned pending=0;
	*first=count,*matched=0;
	for(unsigned i=0;i<count;i++){
		const telnet_marker*m=&markers[i];
		if(m->done||m->failed)continue;
		if(pending++==0)*first=i;
		if(m->matched>*matched)*matched=m->matched;
	}
	return pending;
}

static int clients_ready(int*clients,unsigned count,unsigned generation,
	const char*description,struct test_result*r){
	telnet_marker*markers=calloc(TELNET_TEST_CLIENTS,sizeof(*markers));
	unsigned remaining=count,failed=0,last_remaining=count+1;
	if(!markers)return -1;
	for(unsigned i=0;i<count;i++){
		markers[i].fd=clients[i];
		snprintf(markers[i].text,sizeof(markers[i].text),
			"TELNET-%u-%03u\r\n",generation,i);
		markers[i].length=strlen(markers[i].text);
		if(send_marker(clients[i],markers[i].text,markers[i].length)<0)
			markers[i].failed=true,remaining--,failed++;
	}
	test_wait wait=test_wait_begin("telnet session progress",__FILE__,__LINE__);
	unsigned first=0;
	size_t matched=0;
	for(;;){
		remaining=markers_pending(markers,count,&first,&matched);
		/* Completed sessions reset the stall guard, not a total budget. */
		if(remaining!=last_remaining){
			last_remaining=remaining;
			wait.start=test_wait_now();
		}
		if(!test_wait_check(&wait,remaining,
		   "pending=%u failed=%u first=%u fd=%d matched=%zu",remaining,
		   failed,first,first<count?markers[first].fd:-1,matched))break;
		struct pollfd events[TELNET_TEST_CLIENTS];
		unsigned active=0;
		for(unsigned i=0;i<count;i++){
			if(markers[i].done||markers[i].failed)continue;
			events[active++]=(struct pollfd){.fd=markers[i].fd,.events=POLLIN};
		}
		int ready=poll(events,active,10);
		if(ready<0&&errno==EINTR)continue;
		if(ready<=0)continue;
		for(unsigned n=0;n<active;n++){
			if(!(events[n].revents&(POLLIN|POLLHUP|POLLERR)))continue;
			char bytes[128];
			ssize_t got=recv(events[n].fd,bytes,sizeof(bytes),0);
			if(got<=0){
				for(unsigned i=0;i<count;i++)if(markers[i].fd==events[n].fd&&
				   !markers[i].done&&!markers[i].failed){
					markers[i].failed=true;remaining--;failed++;
				}
				continue;
			}
			for(unsigned i=0;i<count;i++){
				telnet_marker*m=&markers[i];
				if(m->fd!=events[n].fd||m->done||m->failed)continue;
				for(ssize_t at=0;at<got;at++){
					if(bytes[at]==m->text[m->matched]){
						if(++m->matched==m->length){
							m->done=true;remaining--;break;
						}
					}else m->matched=bytes[at]==m->text[0]?1:0;
				}
			}
		}
	}
	test_check(r,remaining==0&&failed==0,description);
	free(markers);
	return remaining||failed?-1:0;
}

static int listener_cleanup_root(void*arg){
	coro_scope*scopes[64]={0};
	unsigned count=0;
	int pair[2],remaining=-1,result;
	(void)arg;
	/* Exhaust this task's scope slots so telnet_server_root cannot admit sessions. */
	while(count<sizeof(scopes)/sizeof(scopes[0])){
		scopes[count]=coro_scope_open(CORO_NEVER);
		if(!scopes[count])break;
		count++;
	}
	if(count!=sizeof(scopes)/sizeof(scopes[0])||errno!=EAGAIN)return -errno;
	if(pipe2(pair,O_CLOEXEC)<0)return -errno;
	result=telnetd_test_listener_cleanup(pair[0],&remaining);
	bool closed=fcntl(pair[0],F_GETFD)<0&&errno==EBADF;
	close(pair[1]);
	test_check(listener_result,result<0&&remaining==-1&&closed,
		"failed session scope closes its listener exactly once");
	for(unsigned i=0;i<count;i++)
		if(coro_scope_close(scopes[i])<0)return -errno;
	coro_fd*owned=NULL;
	if(pipe2(pair,O_CLOEXEC)<0||coro_fd_adopt(pair[0],&owned)<0)return -errno;
	result=telnetd_test_listener_cleanup(pair[0],&remaining);
	closed=fcntl(pair[0],F_GETFD)<0&&errno==EBADF;
	close(pair[1]);
	test_check(listener_result,result<0&&remaining==-1&&closed,
		"failed listener adoption leaves one teardown owner");
	int detached;
	if(coro_fd_detach(owned,&detached)<0)return -errno;
	return 0;
}

int test_telnetd(void){
	struct test_result r={0};
	coro_config master_config={.max_tasks=1};
	test_check(&r,coro_run(&master_config,master_cleanup_root,&r)==0,
		"run pty adoption failure ownership test");
	test_check(&r,telnetd_test_listener_cloexec()==1,
		"telnet listener is close-on-exec before launcher startup");
	coro_config cleanup_config={.max_tasks=8,
		.max_stack_bytes=8*CORO_STACK_DEFAULT,.stack_size=CORO_STACK_DEFAULT};
	listener_result=&r;
	int cleanup=coro_run(&cleanup_config,listener_cleanup_root,NULL);
	test_check(&r,cleanup==0,"run telnet listener ownership tests");
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	struct sockaddr_in address={.sin_family=AF_INET,
		.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},.sin_port=htons(29999)};
	int clients[TELNET_TEST_CLIENTS],status=0,listening=0;
	for(unsigned i=0;i<TELNET_TEST_CLIENTS;i++)clients[i]=-1;
	if(fd<0||bind(fd,(struct sockaddr*)&address,sizeof(address))<0){
		if(fd>=0)close(fd);
		return 1;
	}
	close(fd);
	pid_t child=fork();
	if(child<0)return 1;
	if(!child){
		setenv("CORO_TELNET_LOGIN","1",1);
		char*argv[]={"/bin/nettools","telnetd","-F","-b","127.0.0.1:29999",
			"-l","/bin/coro-selftest-child",NULL};
		execv(argv[0],argv);
		_exit(127);
	}
	test_wait_loop_state("telnet server accepts connections or exits","pid=%d listening=%u",child,(unsigned)listening){
		pid_t exited=waitpid(child,&status,WNOHANG);
		if(exited==child)break;
		int socket=connect_client(ntohs(address.sin_port));
		if(socket>=0){close(socket);listening=1;break;}
		usleep(10000);
	}
	test_check(&r,listening,"start the test telnetd instance");
	for(unsigned i=0;i<TELNET_TEST_CLIENTS;i++){
		clients[i]=connect_retry(ntohs(address.sin_port));
		if(clients[i]<0)break;
	}
	unsigned connected=0;
	for(unsigned i=0;i<TELNET_TEST_CLIENTS;i++)if(clients[i]>=0)connected++;
	test_check(&r,connected==TELNET_TEST_CLIENTS,
		"telnetd reaches its 128-session admission limit");
	clients_ready(clients,connected,1,
		"all 128 login sessions make concurrent progress",&r);
	for(unsigned i=0;i<TELNET_TEST_CLIENTS;i++)close(clients[i]);
	fd=-1;
	int replacement_ready=0;
	test_wait_while(fd<0){
		usleep(10000);
		fd=connect_client(ntohs(address.sin_port));
		if(fd>=0){
			int probe[1]={fd};
			replacement_ready=clients_ready(probe,1,2,
				"probe replacement session",&(struct test_result){0})==0;
			if(!replacement_ready)close(fd),fd=-1;
		}
	}
	test_check(&r,fd>=0&&replacement_ready,
		"abrupt disconnect replacement reports progress");
	if(fd>=0)close(fd);
	kill(child,SIGTERM);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	test_check(&r,WIFSIGNALED(status)&&WTERMSIG(status)==SIGTERM,
		"stop the test telnetd instance");
	printf("nettools telnetd test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}
