/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../terminal/terminal-private.h"
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

static char output[65536];
static size_t used;
static unsigned escape;

static bool append(const char*bytes,size_t count){
	for(size_t i=0;i<count;i++){
		unsigned char value=(unsigned char)bytes[i];
		if(escape==1){escape=value=='['?2:0;continue;}
		if(escape==2){if(value>=0x40&&value<=0x7e)escape=0;continue;}
		if(value==0x1b){escape=1;continue;}
		if(used==sizeof(output)-1)return false;
		output[used++]=(char)value;
	}
	output[used]=0;
	return true;
}

static bool receive(int master,const char*marker){
	struct timespec started,now;
	clock_gettime(CLOCK_MONOTONIC,&started);
	for(;;){
		if(strstr(output,marker))return true;
		clock_gettime(CLOCK_MONOTONIC,&now);
		if(now.tv_sec-started.tv_sec>=180)return false;
		struct pollfd descriptor={.fd=master,.events=POLLIN};
		int ready=poll(&descriptor,1,100);
		if(ready<0&&errno==EINTR)continue;
		if(ready<0||used==sizeof(output)-1)return false;
		if(!ready)continue;
		char bytes[1024];
		ssize_t count=read(master,bytes,sizeof(bytes));
		if(count<=0){if(count<0&&errno==EAGAIN)continue;return false;}
		(void)fwrite(bytes,1,(size_t)count,stdout);
		(void)fflush(stdout);
		if(!append(bytes,(size_t)count))return false;
	}
}

int main(void){
	char*arguments[]={"/kifs/bin/uefi-dxe-load","--shell-worker","/efi/Shell.efi",NULL};
	struct winsize size={.ws_col=100,.ws_row=32};
	int master=-1,status=0;
	pid_t child=terminal_posix_backend.spawn(NULL,&master,&size,arguments[0],arguments);
	bool good=child>0;
	if(good)good=receive(master,"Shell>");
	const char*command="echo UEFI-TERMINAL-OK\r";
	if(good){
		ssize_t sent=write(master,command,strlen(command));
		good=sent==(ssize_t)strlen(command);
	}
	if(good){
		good=receive(master,"UEFI-TERMINAL-OK");
		if(good){
			char*echo=strstr(output,"UEFI-TERMINAL-OK");
			size_t consumed=(size_t)(echo-output)+strlen("UEFI-TERMINAL-OK");
			memmove(output,output+consumed,used-consumed);
			used-=consumed;
			output[used]=0;
			good=receive(master,"UEFI-TERMINAL-OK")&&receive(master,"Shell>");
		}
	}
	if(good)good=write(master,"exit\r",5)==5;
	if(good)good=receive(master,"EFI_STATUS=SUCCESS");
	if(child>0){
		if(!good)kill(-child,SIGKILL);
		while(waitpid(child,&status,0)<0&&errno==EINTR);
		good=good&&WIFEXITED(status)&&WEXITSTATUS(status)==0;
	}
	if(master>=0)close(master);
	if(!good)fprintf(stderr,"%s\n",output);
	printf("%s: UEFI Shell terminal input, output and return\n",good?"PASS":"FAIL");
	return good?0:1;
}
