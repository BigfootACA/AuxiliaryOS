/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<poll.h>
#include<time.h>
#include<string.h>
#include<sys/prctl.h>
#include"network.h"

bool net_policy_caller(ipcbus_call*call){
	struct ipcbus_call_subject subject;
	return ipcbus_call_subject_get(call,&subject)==0&&
		subject.role==AUX_ROLE_SERVICE&&!strcmp(subject.unit,"netd");
}

uint64_t net_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_BOOTTIME,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
}

int net_wait_fd(int fd,short events,int timeout_ms){
	struct pollfd pollfd={.fd=fd,.events=events};
	int r;
	do r=poll(&pollfd,1,timeout_ms);while(r<0&&errno==EINTR);
	return r;
}
