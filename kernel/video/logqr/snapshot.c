/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<generated/build-info.h>
#include<errno.h>
#include<stdarg.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/device-snapshot.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/page.h>
#include<kernel/soc/cpu.h>
#include<kernel/time/timer.h>
#include<config.h>
#include"logqr-private.h"

#define SNAPSHOT_LIMIT (512U*1024U)

typedef struct snapshot_text{
	char*data;
	size_t length;
	size_t capacity;
}snapshot_text;

extern char panic_reason[];

static int text_reserve(snapshot_text*text,size_t extra){
	size_t need=text->length+extra+1U;
	size_t capacity;
	char*data;
	if(need<=text->capacity)return 0;
	if(need>SNAPSHOT_LIMIT)return ENOSPC;
	capacity=text->capacity?text->capacity:4096U;
	while(capacity<need)capacity*=2U;
	if(capacity>SNAPSHOT_LIMIT)capacity=SNAPSHOT_LIMIT;
	if(!(data=realloc(text->data,capacity)))return ENOMEM;
	text->data=data;
	text->capacity=capacity;
	return 0;
}

static int text_append(snapshot_text*text,const char*data,size_t length){
	int r;
	if((r=text_reserve(text,length)))return r;
	memcpy(text->data+text->length,data,length);
	text->length+=length;
	text->data[text->length]=0;
	return 0;
}

static int text_printf(snapshot_text*text,const char*format,...){
	va_list va,check;
	int length,r;
	va_start(va,format);
	va_copy(check,va);
	length=vsnprintf(NULL,0,format,check);
	va_end(check);
	if(length<0||(size_t)length>SNAPSHOT_LIMIT)r=EOVERFLOW;
	else if((r=text_reserve(text,(size_t)length))){}
	else{
		vsnprintf(text->data+text->length,text->capacity-text->length,format,va);
		text->length+=(size_t)length;
	}
	va_end(va);
	return r;
}

static const char*cpu_status_name(cpu_status status){
	switch(status){
		case CPU_RUNNING:return "running";
		case CPU_STOPPED:return "stopped";
		case CPU_STARTING:return "starting";
		case CPU_FAILED:return "failed";
		case CPU_SUSPEND:return "suspended";
		default:return "invalid";
	}
}

static const char*device_status_name(device_status status){
	switch(status){
		case DEVICE_STARTED:return "started";
		case DEVICE_PROBING:return "probing";
		case DEVICE_REMOVING:return "removing";
		case DEVICE_FAILED:return "failed";
		case DEVICE_DEFERRED:return "deferred";
		case DEVICE_STOPPED:return "stopped";
		default:return "not started";
	}
}

static bool error_level_line(const char*line){
	static const char*const levels[]={" ERROR: ","  WARN: ","  CRIT: "," ALERT: "," EMERG: "};
	for(size_t i=0;i<ARRAY_SIZE(levels);i++)if(strstr(line,levels[i]))return true;
	return false;
}

static void trim_line(char*line){
	size_t length=strlen(line);
	while(length&&(line[length-1]=='\n'||line[length-1]=='\r'))line[--length]=0;
}

static int append_devices(snapshot_text*text){
	device_snapshot*snapshot=device_snapshot_take();
	int r=0;
	if(!snapshot){
		r=errno?:ENOMEM;
		if(r==EBUSY)return text_printf(text,"device inventory unavailable: %s\n",strerror(r));
		return r;
	}
	for(size_t i=0;i<device_snapshot_count(snapshot);i++){
		device*dev=device_snapshot_at(snapshot,i);
		const char*driver="unknown";
		const char*reason;
		char error[128];
		if(!dev||dev->status==DEVICE_STARTED||dev->status==DEVICE_REMOVING)continue;
		if(dev->driver&&dev->driver->id[0])driver=dev->driver->id;
		reason=device_status_name(dev->status);
		if(dev->defer_reason&&*dev->defer_reason)reason=dev->defer_reason;
		else if(dev->probe_errno){
			strncpy(error,strerror(dev->probe_errno),sizeof(error)-1);
			error[sizeof(error)-1]=0;
			reason=error;
		}
		if((r=text_printf(text,"not-started: %s (%s): %s%s\n",
			dev->id[0]?dev->id:"unknown",driver,reason,dev->absent?" (absent)":"")))
			break;
	}
	device_snapshot_release(snapshot);
	return r;
}

static int append_cpus(snapshot_text*text){
	int r=0;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(!processor)continue;
		if((r=text_printf(text,"cpu%zu: %s\n",i,cpu_status_name(processor->status))))break;
	}
	return r;
}

static const char*cmdline_reason(char*buffer,size_t length){
	static const char*const keys[]={"androidboot.bootreason","bootreason",
		"androidboot.boot_reason","reset_reason"};
	for(size_t i=0;i<ARRAY_SIZE(keys);i++)
		if(cmdline_get_value(buffer,length,keys[i])&&buffer[0])return buffer;
	return NULL;
}

static int append_boot_reason(snapshot_text*text){
	char buffer[CMDLINE_VALUE_MAX];
	const char*reason=cmdline_reason(buffer,sizeof(buffer));
	if(reason)return text_printf(text,"boot reason: %s\n",reason);
	if(panic_reason[0])
		return text_printf(text,"panic reason: %s\n",panic_reason);
	return 0;
}

int logqr_snapshot_build(void**payload,size_t*length){
	snapshot_text text={0};
	char*line=NULL;
	char last_error[1024]="";
	const char*cmdline;
	uint64_t uptime=timer_read_milliseconds();
	uint64_t cursor=0;
	size_t read;
	int r=0;
	if(!payload||!length)return EINVAL;
	*payload=NULL;
	*length=0;
	if((r=text_printf(&text,"Linux version %s (%s) %s\n",
		CONFIG_VERSION,CONFIG_BUILD_FQDN,CONFIG_BUILD_DATE)))goto out;
	cmdline=cmdline_get();
	if((r=text_printf(&text,"Command line: %s\n",cmdline?cmdline:"")))goto out;
	if((r=text_printf(&text,"Uptime: %"FMT_U64".%03"FMT_U64" s\n",
		uptime/1000U,uptime%1000U)))goto out;
	if((r=text_printf(&text,"Memory: %zu pages total, %zu pages free\n",
		mm_page_total_count(),mm_page_free_count())))goto out;
	if((r=text_printf(&text,"log dropped: %"FMT_U64" lines\n",log_dropped_count())))goto out;
	if((r=append_cpus(&text)))goto out;
	if((r=append_devices(&text)))goto out;
	if((r=append_boot_reason(&text)))goto out;
	if(!(line=malloc(LOG_LINE_MAX))){r=ENOMEM;goto out;}
	for(;;){
		r=log_read(&cursor,line,LOG_LINE_MAX,&read);
		if(r==EAGAIN){r=0;break;}
		if(r)goto out;
		if(!read)continue;
		trim_line(line);
		if(error_level_line(line)){
			strncpy(last_error,line,sizeof(last_error)-1);
			last_error[sizeof(last_error)-1]=0;
		}
		if((r=text_append(&text,line,strlen(line)))||
			(r=text_append(&text,"\n",1)))goto out;
	}
	if((r=text_printf(&text,"last error: %s\n",last_error[0]?last_error:"none")))goto out;
	*payload=text.data;
	*length=text.length;
	text.data=NULL;
out:
	free(line);
	free(text.data);
	return r;
}
