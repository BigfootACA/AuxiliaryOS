/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<pthread.h>
#include<sys/mman.h>
#include<ipcbus.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

typedef struct recv_fixture{
	void*output;
	int channel;
	int fd;
	bool sent;
}recv_fixture;

static uint64_t recv_time(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

static void*recv_sender(void*opaque){
	recv_fixture*fixture=opaque;
	uint64_t deadline=recv_time()+2000;
	while(__atomic_load_n((uint32_t*)fixture->output,__ATOMIC_ACQUIRE)){
		if(recv_time()>=deadline)return NULL;
		usleep(1000);
	}
	if(mprotect(fixture->output,4096,PROT_NONE))return NULL;
	ipcbus_value*value=ipcbus_value_fd(fixture->fd);
	fixture->sent=value&&!ipcbus_send_channel(fixture->channel,value);
	ipcbus_value_free(value);
	return NULL;
}

static void recv_event(int bus,int sub,const ipcbus_message*message,void*opaque){
	(void)bus;(void)sub;(void)message;(void)opaque;
}

static int recv_fd_count(void){
	int count=0;
	for(int fd=0;fd<512;fd++)if(fcntl(fd,F_GETFD)>=0)count++;
	return count;
}

static void test_access_recv(void){
	int bus=ipcbus_create(),channel=-1,sub=-1;
	struct ipcbus_info before,after;
	recv_fixture fixture={.output=MAP_FAILED,.fd=-1};
	pthread_t sender;
	bool ready=false;
	if(bus<0)goto out;
	int flags=fcntl(bus,F_GETFL);
	if(flags<0||fcntl(bus,F_SETFL,flags&~O_NONBLOCK))goto out;
	channel=ipcbus_create_channel(bus,"/ktest/recv-access","Event");
	if(channel<0)goto out;
	sub=ipcbus_subscribe(bus,"/ktest/recv-access","Event",recv_event,NULL);
	if(sub<0||ipcbus_poll(bus,0)<0)goto out;
	if(ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&before)||before.queued)goto out;
	fixture.output=mmap(NULL,4096,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(fixture.output==MAP_FAILED)goto out;
	memset(fixture.output,0xaa,4096);
	fixture.channel=channel;
	fixture.fd=open("/dev/null",O_RDONLY|O_CLOEXEC);
	int before_fds=recv_fd_count();
	if(fixture.fd<0||before_fds<0)goto out;
	if(pthread_create(&sender,NULL,recv_sender,&fixture))goto out;
	ready=true;
	struct ipcbus_recv_args args={.ents=(uintptr_t)fixture.output,
		.ents_cap=1,.timeout_ms=2500};
	int result=ipcbus_sys_recv(bus,&args),error=errno;
	pthread_join(sender,NULL);
	(void)mprotect(fixture.output,4096,PROT_READ|PROT_WRITE);
	ktest_check(fixture.sent&&result<0&&error==EFAULT,
		"recv reports a final copy fault after accepting its writable buffer");
	ktest_check(!ipcbus_sys_ctl(bus,IPCBUS_CTL_INFO,&after)&&
		after.pool_used==before.pool_used&&after.slots_used==before.slots_used,
		"a failed recv returns every undelivered message handle to the pool");
	ktest_check(recv_fd_count()==before_fds,
		"a failed recv does not leave an undisclosed descriptor installed");
out:
	ktest_check(ready,"prepare a receive-copy failure fixture");
	if(fixture.output!=MAP_FAILED)munmap(fixture.output,4096);
	if(fixture.fd>=0)close(fixture.fd);
	if(sub>=0)ipcbus_close(sub);
	if(channel>=0)ipcbus_close(channel);
	if(bus>=0)ipcbus_destroy(bus);
}
KTEST_ACCESS(recv_access,"access-recv",test_access_recv);
