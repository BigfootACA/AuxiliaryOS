/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <ipcbus.h>
#include "access.h"

extern void ktest_check(bool ok,const char *what);

static uint64_t now(void)
{
	struct timespec value;
	clock_gettime(CLOCK_MONOTONIC,&value);
	return (uint64_t)value.tv_sec*1000000000ULL+value.tv_nsec;
}

static void report(const char *name,uint64_t values[9],unsigned iterations)
{
	for(unsigned i=1;i<9;i++){
		uint64_t value=values[i];unsigned at=i;
		while(at&&values[at-1]>value){values[at]=values[at-1];at--;}
		values[at]=value;
	}
	printf("LSM bench: %s iterations=%u median=%llu ns min=%llu ns max=%llu ns\n",name,iterations,
		(unsigned long long)(values[4]/iterations),(unsigned long long)(values[0]/iterations),
		(unsigned long long)(values[8]/iterations));
}

static void security_bench(void)
{
	char commandline[1024]={0};
	int command=open("/proc/cmdline",O_RDONLY);
	if(command<0)return;
	ssize_t bytes=read(command,commandline,sizeof(commandline)-1);
	close(command);
	if(bytes<=0||!strstr(commandline,"ktest_only=security-bench"))return;
	uint64_t calls[9],opens[9],buscalls[9];
	int bus=ipcbus_create();
	bool valid=bus>=0;
	char path[80];
	snprintf(path,sizeof(path),"/tmp/lsm-bench-%u",(unsigned)getpid());
	int created=open(path,O_CREAT|O_RDWR|O_TRUNC,0600);
	if(created<0)valid=false;else close(created);
	unsigned call_errors=0,open_errors=0,bus_errors=0;
	for(unsigned sample=0;sample<9;sample++){
		uint64_t start=now();
		for(unsigned i=0;i<200000;i++)if(getppid()<0)call_errors++;
		calls[sample]=now()-start;
		start=now();
		for(unsigned i=0;i<30000;i++){
			int fd=open(path,O_RDONLY);
			if(fd<0)open_errors++;else close(fd);
		}
		opens[sample]=now()-start;
		start=now();
		for(unsigned i=0;i<20000;i++){
			ipcbus_result reply={0};
			if(ipcbus_call_method(bus,"/bus","Ping",NULL,&reply))bus_errors++;
			else ipcbus_result_release(bus,&reply);
		}
		buscalls[sample]=now()-start;
	}
	if(bus>=0)ipcbus_destroy(bus);
	unlink(path);
	report("getppid",calls,200000);report("open-close",opens,30000);report("ipcbus-Ping",buscalls,20000);
	printf("LSM bench errors: syscall=%u open=%u ipcbus=%u\n",call_errors,open_errors,bus_errors);
	valid=valid&&!call_errors&&!open_errors&&!bus_errors;
	ktest_check(valid,"LSM benchmark operations complete without errors");
}

KTEST_ACCESS(security_bench_test,"security-bench",security_bench);
