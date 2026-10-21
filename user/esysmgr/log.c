/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Everything the manager says, and everything a service with console:
 * log writes, goes to the kernel log as one record a line, at its level:
 * dmesg shows it, and the console while the level is high enough.
 */
#include<errno.h>
#include<fcntl.h>
#include<stdarg.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include"esysmgr.h"

static int kmsg=-1;

void log_init(void){
	if(kmsg<0)kmsg=open("/dev/kmsg",O_WRONLY|O_CLOEXEC|O_NOCTTY);
}

static void emit(const char*text,size_t len){
	if(kmsg>=0&&write(kmsg,text,len)==(ssize_t)len)return;
	// no kernel log to write to: the console, which is what we have
	(void)write(STDERR_FILENO,text,len);
	if(len&&text[len-1]!='\n')(void)write(STDERR_FILENO,"\n",1);
}

void mgr_log(int level,const char*fmt,...){
	char buf[512];
	va_list ap;
	int n=snprintf(buf,sizeof(buf),"<%d>esysmgr: ",level);
	va_start(ap,fmt);
	if(n>0&&(size_t)n<sizeof(buf))n+=vsnprintf(buf+n,sizeof(buf)-(size_t)n,fmt,ap);
	va_end(ap);
	if(n<0)return;
	if((size_t)n>=sizeof(buf))n=sizeof(buf)-1;
	emit(buf,(size_t)n);
}

void log_service_line(const char*unit,pid_t pid,const char*line,size_t len){
	char buf[512];
	int n=snprintf(buf,sizeof(buf),"<%d>%s[%d]: %.*s",LOG_INFO,unit,(int)pid,(int)len,line);
	if(n<0)return;
	if((size_t)n>=sizeof(buf))n=sizeof(buf)-1;
	emit(buf,(size_t)n);
}
