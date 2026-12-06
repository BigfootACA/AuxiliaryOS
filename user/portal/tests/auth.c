/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../portal.h"
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<mbedtls/base64.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

static volatile sig_atomic_t stopping;
static int reply_fd=-1,notify_fd=-1;
static void stop(int signal){(void)signal;stopping=1;}

static int32_t authorize(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	int mode=(uintptr_t)opaque;
	bool allow=false;
	int64_t port;
	(void)call;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"port"),&port)||port!=1)return -EINVAL;
	ipcbus_view_bool(ipcbus_view_get(msg->value,"allow"),&allow);
	(void)write(notify_fd,allow?"A":"D",1);
	if(mode==2)(void)conf_secret_lock(bus);
	return mode?-ESTALE:0;
}

static pid_t backend(int mode){
	int ready[2];
	char c=0;
	if(pipe(ready)<0)return -1;
	pid_t child=fork();
	if(!child){
		close(ready[0]);signal(SIGTERM,stop);
		int bus=ipcbus_create();
		if(bus<0||ipcbus_create_method(bus,"/test/adb-auth","Authorize",authorize,(void*)(uintptr_t)mode)<0)_exit(1);
		notify_fd=ready[1];write(ready[1],"R",1);
		while(!stopping)if(ipcbus_poll(bus,-1)<0&&errno!=EINTR)break;
		ipcbus_destroy(bus);_exit(0);
	}
	close(ready[1]);
	ssize_t count=read(ready[0],&c,1);reply_fd=ready[0];
	return child>0&&count==1&&c=='R'?child:-1;
}

static char backend_stop(pid_t child){
	int status;
	char answer=0;
	if(child>0){kill(child,SIGTERM);waitpid(child,&status,0);}
	if(reply_fd>=0)(void)read(reply_fd,&answer,1);
	if(reply_fd>=0)close(reply_fd);
	reply_fd=-1;return answer;
}

void portal_test_auth(portal*s,int bus,const char*file,const char*master,void(*check)(bool,const char*)){
	static portal_item item;
	unsigned char raw[524]={64};
	char fingerprint[48],path[64]="/system/adb/hosts/",pending[64]="/system/adb/pending/";
	struct stat key_store_before,key_store_after;
	int key_store_status;
	bool key_store_present;
	size_t length,at;
	conf_secret_buffer value={0};
	key_store_status=stat("/etc/adb/adb_keys",&key_store_before);
	key_store_present=key_store_status==0;
	check(key_store_present||errno==ENOENT,"ADB key store starts readable or absent");
	raw[523]=17;
	memset(&item,0,sizeof(item));item.adb_id=77;item.adb_port=1;
	check(!mbedtls_base64_encode((unsigned char*)item.key,sizeof(item.key),&length,raw,sizeof(raw)),"encode transaction key");
	portal_adb_fingerprint(item.key,fingerprint,sizeof(fingerprint));
	at=strlen(path);
	for(size_t i=0;fingerprint[i];i++)if(fingerprint[i]!=':')path[at++]=fingerprint[i];
	path[at]=0;at=strlen(pending);
	for(size_t i=0;fingerprint[i];i++)if(fingerprint[i]!=':')pending[at++]=fingerprint[i];
	pending[at]=0;
	check(portal_adb_answer_to(s,&item,1,true,"/test/adb-auth")<0&&errno==ENOENT,"missing Authorize fails after staging trust");
	check(conf_secret_get(bus,path,&value)<0&&errno==ENOENT&&portal_adb_trust(bus,item.key,false)<0,
		"missing backend leaves no trusted key for reconnect");
	pid_t child=backend(1);
	check(child>0&&portal_adb_answer_to(s,&item,1,true,"/test/adb-auth")<0&&errno==ESTALE,"stale request rejects saved authorization");
	backend_stop(child);
	check(conf_secret_get(bus,path,&value)<0&&errno==ENOENT&&conf_secret_get(bus,pending,&value)<0&&errno==ENOENT,
		"stale authorization rolls back both trust and intent");
	if(key_store_present)
		check(!stat("/etc/adb/adb_keys",&key_store_after)&&
			key_store_after.st_size==key_store_before.st_size&&
			key_store_after.st_mtim.tv_sec==key_store_before.st_mtim.tv_sec&&
			key_store_after.st_mtim.tv_nsec==key_store_before.st_mtim.tv_nsec,
			"failed authorization preserves preinstalled keys");
	else
		check(access("/etc/adb/adb_keys",F_OK)<0&&errno==ENOENT,
			"failed authorization never creates compatibility keys");
	child=backend(2);
	check(child>0&&portal_adb_answer_to(s,&item,1,true,"/test/adb-auth")<0,"disconnect with a locked store fails authorization");
	backend_stop(child);
	check(conf_secret_open(bus,file,master,false)==0,"reopen trust after failed rollback");
	check(portal_adb_trust(bus,item.key,false)<0&&errno==EAGAIN,"durable intent prevents trust after unavailable rollback");
	check(conf_secret_get(bus,pending,&value)==0,"failed rollback preserves durable intent");conf_secret_free(&value);
	child=backend(0);
	check(child>0&&portal_adb_answer_to(s,&item,1,true,"/test/adb-auth")==1,"fresh approval commits a previously aborted key");
	backend_stop(child);
	check(portal_adb_trust(bus,item.key,false)==0&&conf_secret_get(bus,pending,&value)<0&&errno==ENOENT,
		"successful commit clears intent and enables remembered trust");
	child=backend(1);
	check(child>0&&portal_adb_answer_to(s,&item,1,true,"/test/adb-auth")<0,"stale request with prior trust still fails");
	backend_stop(child);
	check(portal_adb_trust(bus,item.key,false)==0,"failed transaction preserves earlier trust");
	child=backend(0);conf_secret_lock(bus);
	check(child>0&&portal_adb_answer_to(s,&item,1,true,"/test/adb-auth")<0,"save failure cannot bypass denial through Authorize");
	check(backend_stop(child)=='D',"failed persistence sends denial rather than approval");
	conf_secret_open(bus,file,master,false);
	conf_secret_delete(bus,path);unlink("/etc/adb/adb_keys");rmdir("/etc/adb");
}
