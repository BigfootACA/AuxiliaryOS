// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"standby.h"

int main(int argc,char**argv){
	ipcbus_result result={0};
	ipcbus_writer writer;
	ipcbus_value*screen=NULL;
	uint64_t buffer[16];
	bool run=false;
	const char*method=NULL;
	int error,bus;
	ipcbus_writer_init(&writer,buffer,sizeof(buffer));
	if((argc==2&&!strcmp(argv[1],"check"))||
		(argc>=4&&!strcmp(argv[1],"run")&&!strcmp(argv[2],"--"))){
		ipcbus_write_map_begin(&writer);
		run=argc>=4;
		method="Admit";
		ipcbus_write_key(&writer,"wait");ipcbus_write_bool(&writer,run);
		if(run)result.timeout_ms=STANDBY_WAIT_MS+10000;
	}else if(argc==3&&!strcmp(argv[1],"screen")){
		if(strcmp(argv[2],"off")&&strcmp(argv[2],"on"))goto usage;
		if(!(screen=ipcbus_value_map())||ipcbus_value_set(screen,"off",
			ipcbus_value_bool(!strcmp(argv[2],"off"))))goto usage;
	}else if(argc==4&&!strcmp(argv[1],"exempt")){
		char*end;
		unsigned long uid;
		if(!*argv[2]||strspn(argv[2],"0123456789")!=strlen(argv[2])||
			(strcmp(argv[3],"on")&&strcmp(argv[3],"off")))goto usage;
		errno=0;
		uid=strtoul(argv[2],&end,10);
		if(errno||*end||uid>=UINT32_MAX)goto usage;
		ipcbus_write_map_begin(&writer);
		method="SetExempt";
		ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,uid);
		ipcbus_write_key(&writer,"exempt");ipcbus_write_bool(&writer,!strcmp(argv[3],"on"));
	}else goto usage;
	if(method)ipcbus_write_map_end(&writer);
	if((bus=ipcbus_create())<0){
		ipcbus_value_free(screen);
		ipcbus_writer_fini(&writer);
		perror("standbyctl");
		return 1;
	}
	if(screen){
		error=ipcbus_write_property(bus,STANDBY_PATH,"Screen",screen)<0?errno:0;
		ipcbus_value_free(screen);
	}else if(ipcbus_call_method_writer(bus,STANDBY_PATH,method,&writer,&result)<0)error=errno;
	else error=result.status<0?-result.status:0;
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	ipcbus_writer_fini(&writer);
	if(error){
		fprintf(stderr,"standbyctl: %s\n",error==EAGAIN?"background work deferred":strerror(error));
		return error==EAGAIN?75:1;
	}
	if(run){
		execvp(argv[3],argv+3);
		error=errno;
		perror(argv[3]);
		return error==ENOENT?127:126;
	}
	return 0;
usage:
	ipcbus_value_free(screen);
	ipcbus_writer_fini(&writer);
	fprintf(stderr,"Usage: standbyctl check | run -- COMMAND [ARG ...] | screen on|off | exempt UID on|off\n");
	return 2;
}
