/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel logger/printk buffer support
 *
 */

#define TAG "logger"
#include<defines.h>
#include<assert.h>
#include<stdarg.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<stdlib.h>
#include<stdio.h>
#include<limits.h>
#include<time.h>
#include<errno.h>
#include<list.h>
#include<kernel/log.h>
#include<value.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/cmdline.h>
#include<kernel/debugging.h>
#include<kernel/timer.h>
#include<kernel/spinlock.h>

#define LOG_ITEM_MAGIC 0xea0a334e
typedef struct log_item{
	uint32_t magic;
	volatile bool flushed:1;
	uint32_t reserved:23;
	log_level level:8;
	timespec time;
	uintn_t*backtrace;
	size_t length;
	char string[];
}log_item;

typedef struct log_backend{
	char name[111];
	log_level level:8;
	log_flush_cb cb;
	void*data;
}log_backend;

list_ext*log_items=NULL;
static spinlock log_lock=spinlock_initiator;
static list_ext*flush_cb=NULL;
static log_level min_level=LOG_DEBUG;
static uint64_t features=\
	LOG_FEATURE_SHOW_TIME|\
	LOG_FEATURE_SHOW_LEVEL|\
	LOG_FEATURE_FAST_FLUSH|\
	LOG_FEATURE_REFLUSH;
static volatile size_t log_usage=0;

REGISTER_EARLY_CMDLINE(loglevel){
	.key="loglevel=",
	.type=cmd_cb_unsigned,
	.target.ptr=&min_level,
	.val_len=sizeof(min_level),
	.min.c=LOG_EMERG,
	.max.c=LOG_VERBOSE,
};
REGISTER_EARLY_CMDLINE(debug){
	.key="debug",
	.type=cmd_cb_bool,
	.target.ptr=&min_level,
	.val_len=sizeof(min_level),
	.real_true_value.c=LOG_DEBUG,
	.have_real_true_value=true,
};
REGISTER_EARLY_CMDLINE(verbose){
	.key="verbose",
	.type=cmd_cb_bool,
	.target.ptr=&min_level,
	.val_len=sizeof(min_level),
	.real_true_value.c=LOG_VERBOSE,
	.have_real_true_value=true,
};

const char*log_level_to_string(log_level level,const char*def){
	switch(level){
		case LOG_VERBOSE:  return "  VERB";
		case LOG_DEBUG:    return " DEBUG";
		case LOG_INFO:     return "  INFO";
		case LOG_NOTICE:   return "NOTICE";
		case LOG_WARNING:  return "  WARN";
		case LOG_ERROR:    return " ERROR";
		case LOG_CRITICAL: return "  CRIT";
		case LOG_ALERT:    return " ALERT";
		case LOG_EMERG:    return " EMERG";
		default:return def;
	}
}

static bool log_check_item(log_item*item){
	if(unlikely(!item))return false;
	if(unlikely(item->magic!=LOG_ITEM_MAGIC))return false;
	if(unlikely(!log_level_to_string(item->level,NULL)))return false;
	if(unlikely(item->length<1))return false;
	return true;
}

static char*log_gen_string(log_item*item,size_t*length){
	char*buff;
	size_t required,len;
	if(length)*length=0;
	if(unlikely(!log_check_item(item)))EPRET(EINVAL);
	required=strlen(item->string)+128;
	if(unlikely(!(buff=zalloc(required))))EPRET(ENOMEM);
	if(has_flag(features,LOG_FEATURE_SHOW_TIME))snlprintf(
		buff,required-1,"[%5"FMT_U64".%06"FMT_U64"] ",
		item->time.sec,item->time.usec
	);
	if(has_flag(features,LOG_FEATURE_SHOW_LEVEL))snlprintf(
		buff,required-1,"%s: ",
		log_level_to_string(item->level,"UNKNOWN")
	);
	strlcat(buff,item->string,required-1);
	strlcat(buff,"\r\n",required-1);
	len=strnlen(buff,required);
	if(length)*length=len;
	return buff;
}

static bool log_flush_cb_name_cmp(list*l,void*d){
	LIST_DATA_DECLARE(c,l,log_backend*);
	return c&&d&&strcasecmp(c->name,d)==0;
}

void log_backend_reflush(log_backend*backend){
	list_ext*l;
	char*buff;
	size_t len=0;
	if(unlikely(!backend))return;
	l=spinlock_with_val(&log_lock,list_ext*,list_first_ext(log_items));
	if(likely(l))do{
		LIST_DATA_DECLARE(item,l,log_item*);
		if(unlikely(!log_check_item(item)))continue;
		if(!item->flushed)continue;
		if(backend->level!=LOG_ALL&&item->level>backend->level)continue;
		if((buff=log_gen_string(item,&len))){
			bool ff=has_flag(features,LOG_FEATURE_FAST_FLUSH);
			if(ff)log_feature_disable(LOG_FEATURE_FAST_FLUSH);
			backend->cb(item->level,buff,len,backend->data);
			if(ff)log_feature_enable(LOG_FEATURE_FAST_FLUSH);
			free(buff);
		}
	}while((l=spinlock_with_val(&log_lock,list_ext*,list_next_ext(l))));
	log_flush_all();
}

log_backend*log_register_flush_cb(const char*name,log_level level,log_flush_cb cb,void*data){
	log_backend info,*backend;
	if(unlikely(!name||!*name||!cb))EPRET(EINVAL);
	if(unlikely(strlen(name)>=sizeof(info.name)))EPRET(EINVAL);
	if(unlikely((list_ext*)list_search_one(
		(list*)flush_cb,
		log_flush_cb_name_cmp,
		(void*)name
	)))EPRET(EEXIST);
	strncpy(info.name,name,sizeof(info.name)-1);
	info.level=level,info.cb=cb,info.data=data;
	if(!(backend=memdup(&info,sizeof(info))))EPRET(ENOMEM);
	if(list_obj_add_new(&flush_cb,backend)!=0)EXPRET(ENOMEM);
	if(has_flag(features,LOG_FEATURE_REFLUSH))
		log_backend_reflush(backend);
	log_printf(LOG_DEBUG,"logger: register backend %s",name);
	return backend;
}

int log_unregister_flush_cb(log_backend*info){
	char name[128];
	if(unlikely(!info))RET(EINVAL);
	log_flush_all();
	if(!list_search_one((list*)flush_cb,list_pointer_comparator,info))RET(ENOENT);
	strncpy(name,info->name,MIN(sizeof(name),sizeof(info->name))-1);
	if(list_obj_del_data(&flush_cb,info,list_default_free)!=0)EXRET(EBUSY);
	log_printf_noflush(LOG_DEBUG,"logger: unregister backend %s",name);
	RET(0);
}

int log_unregister_flush_cb_by_name(const char*name){
	list_ext*l;
	if(unlikely(!name))RET(EINVAL);
	l=(list_ext*)list_search_one(
		(list*)flush_cb,
		log_flush_cb_name_cmp,
		(void*)name
	);
	if(unlikely(!l))RET(ENOENT);
	RET(log_unregister_flush_cb(LIST_DATA(l,log_backend*)));
}

static void log_flush(log_item*item){
	list_ext*l;
	char*buff;
	size_t len;
	bool flushed=false;
	static spinlock lock=spinlock_initiator;
	if(unlikely(!log_check_item(item)))return;
	if(!flush_cb||item->flushed)return;
	item->flushed=true;
	if(unlikely(!(buff=log_gen_string(item,&len)))){
		item->flushed=false;
		return;
	}
	spinlock_lock(&lock);
	if(likely((l=list_first_ext(flush_cb))))do{
		LIST_DATA_DECLARE(info,l,log_backend*);
		if(unlikely(!info||!info->name[0]||!info->cb))continue;
		if(info->level!=LOG_ALL&&item->level>info->level)continue;
		bool ff=has_flag(features,LOG_FEATURE_FAST_FLUSH);
		if(ff)log_feature_disable(LOG_FEATURE_FAST_FLUSH);
		if(info->cb(item->level,buff,len,info->data))flushed=true;
		if(ff)log_feature_enable(LOG_FEATURE_FAST_FLUSH);
	}while((l=list_next_ext(l)));
	if(!flushed)item->flushed=false;
	spinlock_unlock(&lock);
	free(buff);
}

static bool log_remove_first(void){
	list_ext*l;
	size_t len;
	l=spinlock_with_val(&log_lock,list_ext*,list_first_ext(log_items));
	if(unlikely(!l))return false;
	LIST_DATA_DECLARE(item,l,log_item*);
	if(unlikely(!log_check_item(item)))return false;
	len=sizeof(log_item)+item->length;
	log_flush(item);
	if(len<log_usage)log_usage-=len;
	if(item->backtrace)free(item->backtrace);
	spinlock_with(&log_lock,list_obj_del((list**)&log_items,(list*)l,NULL));
	free(item);
	return true;
}

static log_item*log_item_alloc(size_t required){
	log_item*item;
	while(log_usage>=LOG_MAX_USAGE)
		log_remove_first();
	do{item=zalloc(required);}
	while(!item&&log_remove_first());
	return item;
}

void log_flush_all(void){
	list_ext*l;
	l=spinlock_with_val(&log_lock,list_ext*,list_first_ext(log_items));
	if(likely(l))do{
		LIST_DATA_DECLARE(item,l,log_item*);
		if(likely(item))log_flush(item);
	}while((l=spinlock_with_val(&log_lock,list_ext*,list_next_ext(l))));
}

void log_feature_enable(uint64_t feature){
	features|=feature;
}

void log_feature_disable(uint64_t feature){
	features&=~feature;
}

static void log_print_spilt(int skip,bool flush,log_level level,const char*str,size_t len){
	log_item*item;
	size_t required;
	if(unlikely(!str||!*str||level>min_level||len<=0))return;
	if(unlikely(!log_level_to_string(level,NULL)))return;
	required=sizeof(log_item)+len+1;
	if(unlikely(required>PAGE_SIZE))return;
	item=log_item_alloc(required);
	PANIC_IF(!item,"Cannot allocate log item");
	log_usage+=required;
	item->magic=LOG_ITEM_MAGIC;
	item->level=level;
	item->length=required;
	timer_read_timespec(&item->time);
	strncpy(item->string,str,len);
	item->backtrace=stack_backtrace_alloc(skip+1,NULL);
	spinlock_with(&log_lock,list_obj_add_new(&log_items,item));
	if(flush&&has_flag(features,LOG_FEATURE_FAST_FLUSH))
		log_flush_all();
}

static void log_print_int(int skip,bool flush,log_level level,const char*str){
	size_t len;
	char*ptr=(char*)str,*c;
	while(ptr){
		len=(c=strchr(ptr,'\n'))?c-ptr:strlen(ptr);
		while(len>0&&(str[len-1]=='\n'||str[len-1]=='\r'))len--;
		log_print_spilt(skip+1,flush,level,ptr,len);
		ptr=c?c+1:NULL;
	}
}

static void log_vprintf_int(int skip,bool flush,log_level level,const char*fmt,va_list va){
	char*buffer=NULL;
	if(unlikely(!fmt))return;
	if(unlikely(vasprintf(&buffer,fmt,va)<0))return;
	log_print_int(skip+1,flush,level,buffer);
	free(buffer);
}

void log_print(log_level level,const char*str){
	if(unlikely(!str))return;
	log_print_int(1,true,level,str);
}

void log_vprintf(log_level level,const char*fmt,va_list va){
	if(unlikely(!fmt))return;
	log_vprintf_int(1,true,level,fmt,va);
}

void log_printf(log_level level,const char*fmt,...){
	va_list va;
	if(unlikely(!fmt))return;
	va_start(va,fmt);
	log_vprintf_int(1,true,level,fmt,va);
	va_end(va);
}

void log_printf_noflush(log_level level,const char*fmt,...){
	va_list va;
	if(unlikely(!fmt))return;
	va_start(va,fmt);
	log_vprintf_int(1,false,level,fmt,va);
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
	can_print=min_level>=LOG_VERBOSE;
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
		log_printf_noflush(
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
