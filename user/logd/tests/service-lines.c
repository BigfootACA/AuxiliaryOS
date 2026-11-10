/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<aux-log.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/prctl.h>
#include<sys/socket.h>
#include<sys/wait.h>

extern int logd_test_line_writer(void);
extern void logd_test_lines(void(*check)(bool,const char*));

static aux_log_record records[16];
static unsigned count;

static void pause_ms(unsigned ms){
	struct timespec ts={.tv_sec=ms/1000,.tv_nsec=(ms%1000)*1000000};
	nanosleep(&ts,NULL);
}

static bool touch(const char*path){
	int fd=open(path,O_WRONLY|O_CREAT|O_CLOEXEC,0644);
	if(fd<0)return false;
	close(fd);
	return true;
}

static bool await(const char*path){
	test_wait_loop_state("logd line-writer release file appears","path=%s present=0",path){
		if(access(path,F_OK)==0)return true;
		pause_ms(50);
	}
}

int logd_test_line_writer(void){
	int gate[2],report[2],type,domain,flags;
	socklen_t size=sizeof(type);
	for(int fd=1;fd<=2;fd++){
		if(getsockopt(fd,SOL_SOCKET,SO_TYPE,&type,&size)<0||type!=SOCK_STREAM||
			getsockopt(fd,SOL_SOCKET,SO_DOMAIN,&domain,&size)<0||domain!=AF_UNIX||
			(flags=fcntl(fd,F_GETFL))<0||!(flags&O_NONBLOCK))return 1;
	}
	struct ucred peer;
	size=sizeof(peer);
	if(getsockopt(1,SOL_SOCKET,SO_PEERCRED,&peer,&size)<0||peer.pid<=1)return 2;
	if(pipe2(gate,O_CLOEXEC)<0||pipe2(report,O_CLOEXEC)<0)return 3;
	if(write(1,"parent ",7)!=7)return 4;
	pid_t child=fork();
	if(!child){
		char go;
		close(gate[1]),close(report[0]);
		if(setgid(1234)||setuid(1234)||prctl(PR_SET_NAME,"line-child",0,0,0))_exit(1);
		if(write(1,"child ",6)!=6||write(report[1],"x",1)!=1||read(gate[0],&go,1)!=1)_exit(2);
		if(write(1,"tail\nexit fragment",18)!=18)_exit(3);
		if(!await("/run/logd-lines-child-exit"))_exit(4);
		_exit(0);
	}
	if(child<0)return 5;
	close(gate[0]),close(report[1]);
	char go;
	if(read(report[0],&go,1)!=1||!touch("/run/logd-lines-ready")||!await("/run/logd-lines-next"))return 6;
	if(write(1,"tail\n",5)!=5||write(gate[1],"x",1)!=1)return 7;
	int status;
	if(waitpid(child,&status,0)!=child||status||!await("/run/logd-lines-end"))return 8;
	char longline[513];
	memset(longline,'L',511),memcpy(longline+511,"z\n",2);
	if(write(1,longline,sizeof(longline))!=sizeof(longline)||write(1,"credential before",17)!=17)return 9;
	if(setgid(1234)||setuid(1234)||write(1,"credential after\nEOF fragment",29)!=29)return 10;
	close(1);
	return await("/run/logd-lines-stop")?0:11;
}

static int service(int bus,const char*method,const char*name){
	ipcbus_value*v=ipcbus_value_map();
	ipcbus_value_set(v,"name",ipcbus_value_string(name));
	ipcbus_result result={.timeout_ms=TEST_WAIT_MS};
	int r=ipcbus_call_method(bus,"/system/esysmgr",method,v,&result);
	ipcbus_value_free(v);
	if(r<0)return -1;
	r=result.status;
	ipcbus_result_release(bus,&result);
	return r;
}

static void collect(const aux_log_record*r,void*opaque){
	(void)opaque;
	if(count<16)records[count++]=*r;
}

static void read_lines(int bus,unsigned want){
	test_wait_loop_state("logd collects the expected line count","count=%u expected=%u",count,want){
		aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1,.unit="test-lines-log"};
		count=0;
		if(aux_log_read(bus,&q,collect,NULL,NULL)<0)break;
		if(count>=want)break;
		pause_ms(50);
	}
}

void logd_test_lines(void(*check)(bool,const char*)){
	const char*unit="/run/esysmgr/units/test-lines-log.yaml";
	const char*paths[]={"/run/logd-lines-ready","/run/logd-lines-next","/run/logd-lines-end","/run/logd-lines-stop","/run/logd-lines-child-exit"};
	for(unsigned i=0;i<5;i++)unlink(paths[i]);
	int bus=ipcbus_create();
	FILE*f=fopen(unit,"w");
	if(bus<0||!f){if(f)fclose(f);check(false,"prepare line assembly service");goto out;}
	fputs("name: test-lines-log\ntype: service\nservice:\n  mode: foreground\n  console: log\n"
		"  actions:\n    start:\n      command: /bin/logd-selftest --lines\n",f);
	fclose(f);
	check(!service(bus,"DaemonReload","")&&!service(bus,"Start","test-lines-log")&&await(paths[0]),
		"init installs nonblocking Unix streams created by logd on both output fds");
	pause_ms(300);
	read_lines(bus,0);
	check(count==0,"interleaved live writers keep separate partial lines without an idle flush");
	check(touch(paths[1]),"release interleaved partial writers");
	read_lines(bus,2);
	(void)touch(paths[4]);
	read_lines(bus,3);
	bool ok=count==3&&!strcmp(records[0].message,"parent tail")&&!strcmp(records[1].message,"child tail")&&
		!strcmp(records[2].message,"exit fragment")&&records[0].pid!=records[1].pid&&
		records[1].pid==records[2].pid&&records[1].uid==1234&&records[2].gid==1234&&
		!strcmp(records[1].comm,"line-child")&&!strcmp(records[2].stream,"stdout");
	check(ok,"partial lines join only their writer's bytes and retain fork credentials and comm");
	check(ok&&kill(records[0].pid,0)==0,"writer exit flushes its fragment while another writer keeps the stream open");
	check(touch(paths[2]),"release size, credential change and EOF cases");
	read_lines(bus,8);
	check(count==8&&strlen(records[3].message)==511&&strspn(records[3].message,"L")==511&&
		!strcmp(records[4].message,"z"),"a line at the size bound flushes once and preserves its remaining bytes");
	check(count==8&&!strcmp(records[5].message,"credential before")&&!strcmp(records[6].message,"credential after")&&
		records[5].pid==records[6].pid&&records[5].uid==0&&records[6].uid==1234&&records[6].gid==1234,
		"credential changes cannot relabel a writer's earlier partial line");
	check(count==8&&!strcmp(records[7].message,"EOF fragment")&&kill(records[7].pid,0)==0,
		"stream EOF flushes a partial line while its writer remains alive");
	(void)touch(paths[3]);
	(void)service(bus,"Stop","test-lines-log");
out:
	unlink(unit);
	for(unsigned i=0;i<5;i++)unlink(paths[i]);
	if(bus>=0){(void)service(bus,"DaemonReload","");ipcbus_destroy(bus);}
}
