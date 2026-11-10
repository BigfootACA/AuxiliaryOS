/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _TESTS_WAIT_H
#define _TESTS_WAIT_H
#include<stdbool.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdio.h>
#include<stdlib.h>
#include<errno.h>
#include<time.h>
#include<unistd.h>
#include<sys/wait.h>
#include<poll.h>

/* Largest measured ktest group:83s. Individual waits get a300s failure guard. */
#ifndef TEST_WAIT_MS
#define TEST_WAIT_MS UINT64_C(300000)
#endif

typedef struct test_wait{
	uint64_t start,limit;
	const char*condition,*file;
	unsigned line;
}test_wait;

static inline uint64_t test_wait_now(void){
	struct timespec ts;
	int saved=errno;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)){
		fprintf(stderr,"FAIL: test wait clock; last errno=%d\n",errno);
		_exit(1);
	}
	errno=saved;
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static inline test_wait test_wait_begin(const char*condition,const char*file,unsigned line){
	return (test_wait){.start=test_wait_now(),.limit=TEST_WAIT_MS,
		.condition=condition,.file=file,.line=line};
}

static inline bool test_wait_check(test_wait*wait,bool pending,const char*format,...)
	__attribute__((format(printf,3,4)));
static inline bool test_wait_check(test_wait*wait,bool pending,const char*format,...){
	if(!pending)return false;
	uint64_t elapsed=test_wait_now()-wait->start;
	if(elapsed<wait->limit)return true;
	fprintf(stderr,"FAIL: test wait expired: %s at %s:%u; last state=",
		wait->condition,wait->file,wait->line);
	va_list args;
	va_start(args,format);
	vfprintf(stderr,format,args);
	va_end(args);
	fprintf(stderr,"; elapsed=%llu limit=%llu ms\n",
		(unsigned long long)elapsed,(unsigned long long)wait->limit);
	fflush(stderr);
	_exit(1);
}

#define test_wait_while_state(condition,format,...) \
	for(test_wait _test_wait=test_wait_begin(#condition,__FILE__,__LINE__); \
		test_wait_check(&_test_wait,!!(condition),format,##__VA_ARGS__);)
#define test_wait_while(...) test_wait_while_state((__VA_ARGS__),"pending=1")
#define test_wait_loop_state(condition,format,...) \
	for(test_wait _test_wait=test_wait_begin(condition,__FILE__,__LINE__); \
		(test_wait_check(&_test_wait,true,format,##__VA_ARGS__),true);)
#define test_wait_loop(condition) \
	test_wait_loop_state(condition,"success_predicate=0")

static inline pid_t test_wait_child(pid_t pid,int*status,int options,const char*file,unsigned line){
	if(options&WNOHANG)return waitpid(pid,status,options);
	test_wait wait=test_wait_begin("child exits",file,line);
	for(;;){
		pid_t result=waitpid(pid,status,options|WNOHANG);
		if(result>0)return result;
		if(result<0){
			if(errno==EINTR)continue;
			if(pid<0)return result;
			fprintf(stderr,"FAIL: test wait failed: child exits at %s:%u; last pid=%d result=%d errno=%d\n",
				file,line,pid,result,errno);
			fflush(stderr);
			_exit(1);
		}
		test_wait_check(&wait,true,"pid=%d result=%d options=%d",pid,result,options);
		usleep(1000);
	}
}
#define test_waitpid(pid,status,options) \
	test_wait_child((pid),(status),(options),__FILE__,__LINE__)

static inline int test_wait_poll_impl(struct pollfd*fds,nfds_t count,int ms,
	const char*file,unsigned line){
	if(ms>=0)return poll(fds,count,ms);
	test_wait wait=test_wait_begin("descriptor readiness",file,line);
	int result=poll(fds,count,(int)wait.limit);
	if(!result){
		fprintf(stderr,"FAIL: test wait failed: descriptor readiness at %s:%u; last nfds=%llu fd=%d events=%#x revents=%#x result=0 elapsed=%llu ms\n",
			file,line,(unsigned long long)count,count&&fds?fds[0].fd:-1,
			count&&fds?fds[0].events:0,count&&fds?fds[0].revents:0,
			(unsigned long long)(test_wait_now()-wait.start));
		fflush(stderr);
		_exit(1);
	}
	return result;
}
#define test_wait_poll(fds,count,ms) \
	test_wait_poll_impl((fds),(count),(ms),__FILE__,__LINE__)
#endif
