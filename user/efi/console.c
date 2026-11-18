/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<aux/efi.h>
#include<ipcbus.h>
#include<pthread.h>
#include<termios.h>
#include<sys/eventfd.h>
#include<unistd.h>
#include<fcntl.h>
#include<poll.h>
#include<errno.h>
#include<stdint.h>

typedef struct console_run{
	aux_efi_run_request*request;
	int input;
	int finished;
	int result;
	int error;
}console_run;

static void*execute(void*context){
	console_run*run=context;
	int bus=ipcbus_create();
	const int streams[]={run->input,1,2};
	run->result=bus<0?-1:aux_efi_run_streams(bus,run->request,streams);
	run->error=errno;
	if(bus>=0)close(bus);
	(void)eventfd_write(run->finished,1);
	return NULL;
}

/* Only the foreground client reads its terminal; UART workers get a pipe. */
int efi_console_run(aux_efi_run_request*request){
	struct termios original,raw;
	if(tcgetattr(0,&original)<0){
		int bus=ipcbus_create();
		if(bus<0)return -1;
		int result=aux_efi_run(bus,request),error=errno;
		close(bus);errno=error;
		return result;
	}
	int input[2]={-1,-1},finished=-1,result=-1,error=0;
	bool changed=false,started=false;
	pthread_t thread;
	if(pipe2(input,O_CLOEXEC|O_NONBLOCK)<0)goto done;
	if((finished=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK))<0)goto done;
	raw=original;
	cfmakeraw(&raw);
	if(tcsetattr(0,TCSANOW,&raw)<0)goto done;
	changed=true;
	console_run run={.request=request,.input=input[0],.finished=finished};
	int created=pthread_create(&thread,NULL,execute,&run);
	if(created){errno=created;goto done;}
	started=true;
	uint8_t bytes[256];
	size_t pending=0,offset=0;
	for(;;){
		struct pollfd fds[]={
			{.fd=finished,.events=POLLIN},
			{.fd=pending?-1:0,.events=POLLIN},
			{.fd=pending?input[1]:-1,.events=POLLOUT},
		};
		int ready=poll(fds,3,-1);
		if(ready<0){if(errno==EINTR)continue;break;}
		if(fds[0].revents)break;
		if(fds[1].revents&POLLIN){
			ssize_t got=read(0,bytes,sizeof(bytes));
			if(got>0){pending=(size_t)got;offset=0;}
		}
		if(fds[2].revents&POLLOUT){
			ssize_t sent=write(input[1],bytes+offset,pending);
			if(sent>0){offset+=(size_t)sent;pending-=(size_t)sent;}
		}
	}
	pthread_join(thread,NULL);
	started=false;
	result=run.result;
	errno=run.error;
done:
	error=errno;
	if(started)pthread_join(thread,NULL);
	if(changed)(void)tcsetattr(0,TCSAFLUSH,&original);
	if(finished>=0)close(finished);
	for(unsigned i=0;i<2;i++)if(input[i]>=0)close(input[i]);
	errno=error;
	return result;
}
