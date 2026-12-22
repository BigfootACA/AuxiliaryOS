/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * eventfd, timerfd and signalfd, prctl and resource limits. Every number
 * here is the generic one, which ARM takes as it is.
 */

#include<stdint.h>
#include<stdarg.h>
#include<errno.h>
#include<unistd.h>
#include<syscall.h>
#include<signal.h>
#include<sys/eventfd.h>
#include<sys/timerfd.h>
#include<sys/signalfd.h>
#include<sys/prctl.h>
#include<sys/resource.h>

extern void __ipcbus_credentials_changed(void) __attribute__((weak));

#if WORD_SIZE==4
#define SYS_eventfd2        19
#define SYS_signalfd4       74
#define SYS_timerfd_create  85
// the 64 bit time forms, which a 32 bit caller has to name
#define SYS_timerfd_settime 411
#define SYS_timerfd_gettime 410
#define SYS_prctl           167
#define SYS_prlimit64       261
#elif defined(__x86_64__)
#define SYS_eventfd2        290
#define SYS_signalfd4       289
#define SYS_timerfd_create  283
#define SYS_timerfd_settime 286
#define SYS_timerfd_gettime 287
#define SYS_prctl           157
#define SYS_prlimit64       302
#else
#define SYS_eventfd2        19
#define SYS_signalfd4       74
#define SYS_timerfd_create  85
#define SYS_timerfd_settime 86
#define SYS_timerfd_gettime 87
#define SYS_prctl           167
#define SYS_prlimit64       261
#endif

static intn_t result(intn_t r){
	if(r<0){
		errno=(int)-r;
		return -1;
	}
	return r;
}

int eventfd(unsigned initval,int flags){
	return (int)result(syscall(SYS_eventfd2,(uintn_t)initval,(uintn_t)flags));
}

int eventfd_read(int fd,eventfd_t*value){
	return read(fd,value,sizeof(*value))==sizeof(*value)?0:-1;
}

int eventfd_write(int fd,eventfd_t value){
	return write(fd,&value,sizeof(value))==sizeof(value)?0:-1;
}

int timerfd_create(clockid_t clock,int flags){
	return (int)result(syscall(SYS_timerfd_create,(uintn_t)clock,(uintn_t)flags));
}

int timerfd_settime(int fd,int flags,const struct itimerspec*value,struct itimerspec*old){
	return (int)result(syscall(SYS_timerfd_settime,(uintn_t)fd,(uintn_t)flags,(uintn_t)value,(uintn_t)old));
}

int timerfd_gettime(int fd,struct itimerspec*value){
	return (int)result(syscall(SYS_timerfd_gettime,(uintn_t)fd,(uintn_t)value));
}

int signalfd(int fd,const sigset_t*mask,int flags){
	return (int)result(syscall(SYS_signalfd4,(uintn_t)(intn_t)fd,(uintn_t)mask,8,(uintn_t)flags));
}

int prctl(int option,...){
	uintn_t args[4];
	va_list ap;
	va_start(ap,option);
	for(int i=0;i<4;i++)args[i]=va_arg(ap,uintn_t);
	va_end(ap);
	int rc=(int)result(syscall(SYS_prctl,(uintn_t)option,args[0],args[1],args[2],args[3]));
	if(!rc&&option==PR_AUX_SET_EXEC_ROLE&&__ipcbus_credentials_changed)
		__ipcbus_credentials_changed();
	return rc;
}

int prlimit(pid_t pid,int resource,const struct rlimit*new_limit,struct rlimit*old_limit){
	return (int)result(syscall(SYS_prlimit64,(uintn_t)pid,(uintn_t)resource,(uintn_t)new_limit,(uintn_t)old_limit));
}

int getrlimit(int resource,struct rlimit*limit){
	return prlimit(0,resource,NULL,limit);
}

int setrlimit(int resource,const struct rlimit*limit){
	return prlimit(0,resource,limit,NULL);
}
