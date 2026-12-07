#define TAG "logger"
#include<defines.h>
#include<stdarg.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<stdlib.h>
#include<stdio.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include "log-private.h"

#undef log_printf
#undef log_print

static void log_print_split(int skip,bool flush,log_level level,const char*str,size_t len,bool force){
	size_t chunk;
	(void)skip;
	if(unlikely(!str||!*str||(!force&&!log_level_enabled(level))||len<=0))return;
	if(unlikely(!log_level_to_string(level,NULL)))return;
	while(len){
		chunk=MIN(len,LOG_RECORD_MAX-129U);
		if(unlikely(kern_panic_in_progress())){
			enum log_panic_flush_result result;
			/* Flush the ring so the formatted record reaches backends once. */
			if(!log_buffer_write(level,str,chunk))result=LOG_PANIC_FLUSH_RAW;
			else result=log_panic_flush();
			/* A deferred record stays in the ring for the next panic flush. */
			if(result==LOG_PANIC_FLUSH_RAW&&!log_panic_write(str,chunk))
				(void)log_panic_ramoops_write(str,chunk);
			str+=chunk;
			len-=chunk;
			continue;
		}
		if(unlikely(!log_buffer_write(level,str,chunk)))return;
		str+=chunk;
		len-=chunk;
	}
	if(flush)log_flush_try();
}

static void log_print_int(int skip,bool flush,log_level level,const char*str,bool force){
	size_t len;
	char*ptr=(char*)str,*c;
	while(ptr){
		len=(c=strchr(ptr,'\n'))?c-ptr:strlen(ptr);
		while(len>0&&(ptr[len-1]=='\n'||ptr[len-1]=='\r'))len--;
		log_print_split(skip+1,flush,level,ptr,len,force);
		ptr=c?c+1:NULL;
	}
}

static void log_vprintf_int(int skip,bool flush,log_level level,const char*fmt,va_list va,bool force){
	char*buffer=NULL;
	if(unlikely(!fmt))return;
	/*
	 * A record below the enabled level is dropped once it is written out, so
	 * do not format it at all: every syscall logs one at verbose level.
	 */
	if(!force&&!log_level_enabled(level))return;
	if(level==LOG_EMERG){
		char emergency[1024];
		vsnprintf(emergency,sizeof(emergency),fmt,va);
		log_print_int(skip+1,flush,level,emergency,force);
		return;
	}
	if(unlikely(vasprintf(&buffer,fmt,va)<0))return;
	log_print_int(skip+1,flush,level,buffer,force);
	free(buffer);
}

void log_print(log_level level,const char*str){
	if(unlikely(!str))return;
	log_print_int(1,true,level,str,false);
}

void log_vprintf(log_level level,const char*fmt,va_list va){
	if(unlikely(!fmt))return;
	log_vprintf_int(1,true,level,fmt,va,false);
}

void log_vprintf_dynamic(log_level level,const char*fmt,va_list va){
	if(unlikely(!fmt))return;
	log_vprintf_int(1,true,level,fmt,va,true);
}

void log_printf_dynamic(log_level level,const char*fmt,...){
	va_list va;
	if(unlikely(!fmt))return;
	va_start(va,fmt);
	log_vprintf_int(1,true,level,fmt,va,true);
	va_end(va);
}

void log_printf(log_level level,const char*fmt,...){
	va_list va;
	if(unlikely(!fmt))return;
	va_start(va,fmt);
	log_vprintf_int(1,true,level,fmt,va,false);
	va_end(va);
}

void log_printf_buffered_for_test(log_level level,const char*fmt,...){
	va_list va;
	if(unlikely(!fmt))return;
	va_start(va,fmt);
	log_vprintf_int(1,false,level,fmt,va,false);
	va_end(va);
}

int log_trace_errno(int err,const char*file,int line,const char*func){
	if(err==0){
		errno=0;
		return 0;
	}
	bool can_print;
	static bool inited=false;
	static struct{
		uint64_t msec;
		const char*func;
		const char*file;
		int line;
		int err;
	}lasts[8];
	uint64_t msec=timer_read_milliseconds();
	if(err<0)err=-err;
	can_print=log_level_enabled(LOG_VERBOSE);
	if(can_print){
		if(!inited){
			memzero(lasts,sizeof(lasts));
			inited=true;
		}else for(int i=0;i<ARRAYLEN(lasts);i++){
			if(lasts[i].file!=file)continue;
			if(lasts[i].func!=func)continue;
			if(lasts[i].line!=line)continue;
			if(lasts[i].err!=err)continue;
			if(msec-lasts[i].msec>3000)continue;
			lasts[i].msec=msec;
			can_print=false;
			break;
		}
	}
	if(can_print){
		log_printf(
			LOG_VERBOSE,
			"errno %d (%s) found at %s@%s:%d",
			err,strerror(err),file,func,line
		);
		for(int i=1;i<ARRAYLEN(lasts);i++){
			lasts[i-1].file=lasts[i].file;
			lasts[i-1].func=lasts[i].func;
			lasts[i-1].line=lasts[i].line;
			lasts[i-1].err=lasts[i].err;
		}
		int ptr=ARRAYLEN(lasts)-1;
		lasts[ptr].file=file;
		lasts[ptr].func=func;
		lasts[ptr].line=line;
		lasts[ptr].err=err;
		lasts[ptr].msec=msec;
	}
	errno=err;
	return err;
}
