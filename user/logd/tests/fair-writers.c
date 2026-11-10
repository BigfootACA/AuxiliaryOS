/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<tests/wait.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<string.h>
#include<unistd.h>
#include<sys/wait.h>

#define WRITERS 80

extern void logd_test_fair_writers(void(*check)(bool,const char*));

static int arrived(int bus,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	unsigned*count=opaque;
	(void)bus;(void)m;
	(*count)++;
	ipcbus_reply(call,0,NULL);
	return 0;
}

static void queued_writers(void(*check)(bool,const char*),bool users){
	pid_t children[WRITERS];
	int report[2]={-1,-1},release[2]={-1,-1},method=-1;
	unsigned created=0,delivered=0,accepted=0;
	bool ok=true;
	const char*path="/tests/logd/fairness";
	int server=ipcbus_create_ex(IPCBUS_CLOEXEC|IPCBUS_FAIR_CALLS,0);
	if(server<0||pipe2(report,O_CLOEXEC)<0||pipe2(release,O_CLOEXEC)<0){ok=false;goto out;}
	if(ipcbus_set_mode(server,0111)<0||(method=ipcbus_create_method(server,path,"Queue",arrived,&delivered))<0){ok=false;goto out;}
	for(unsigned i=0;i<WRITERS;i++){
		pid_t pid=fork();
		if(!pid){
			char result=0,done;
			close(report[0]),close(release[1]),close(method),close(server);
			if(users&&(setgid(1000+i)<0||setuid(1000+i)<0))_exit(1);
			int client=ipcbus_create();
			if(client>=0&&ipcbus_call_method_oneway(client,path,"Queue",NULL)==0)result=1;
			if(write(report[1],&result,1)!=1)_exit(2);
			if(read(release[0],&done,1)!=1)_exit(3);
			if(client>=0)ipcbus_destroy(client);
			_exit(result?0:4);
		}
		if(pid<0){ok=false;break;}
		children[created++]=pid;
	}
	close(report[1]),report[1]=-1;
	close(release[0]),release[0]=-1;
	for(unsigned i=0;i<created;i++){
		struct pollfd p={.fd=report[0],.events=POLLIN};
		char result;
		if(test_wait_poll(&p,1,-1)<=0||read(report[0],&result,1)!=1){ok=false;break;}
		if(result)accepted++;
	}
	check(ok&&created==WRITERS&&accepted==WRITERS,users?
		"80 distinct users can hold queued calls without a fixed UID table cap":
		"80 concurrent root processes can hold queued calls without a fixed PID table cap");
	/* Keep every caller alive until all messages have been queued. */
	for(unsigned i=0;i<WRITERS&&delivered<accepted;i++)if(ipcbus_poll(server,0)<0){ok=false;break;}
	check(ok&&delivered==WRITERS,"all admitted writers are dispatched exactly once");
	char done[WRITERS];
	memset(done,1,sizeof(done));
	if(ok&&created&&write(release[1],done,created)!=(ssize_t)created)ok=false;
out:
	for(unsigned i=0;i<created;i++){
		int status;
		if(!ok)kill(children[i],SIGKILL);
		if(waitpid(children[i],&status,0)!=children[i]||!WIFEXITED(status)||WEXITSTATUS(status))ok=false;
	}
	check(ok&&created==WRITERS,"concurrent fairness writers exit cleanly");
	for(unsigned i=0;i<2;i++){
		if(report[i]>=0)close(report[i]);
		if(release[i]>=0)close(release[i]);
	}
	if(server>=0)ipcbus_destroy(server);
}

void logd_test_fair_writers(void(*check)(bool,const char*)){
	queued_writers(check,false);
	queued_writers(check,true);
}
