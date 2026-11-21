/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"alarmd.h"
#include<errno.h>
#include<time.h>
#include<string.h>
#include<stdlib.h>

typedef struct alarmd_rtc{
	int bus;
	int subscription;
	int time_subscription;
	char path[256];
	int64_t instance;
	alarmd_backend backend;
}alarmd_rtc;

typedef struct alarmd_rtc_cursor{
	uint64_t generation;
	char path[256];
}alarmd_rtc_cursor;

static bool alarmd_rtc_can_set_alarm(int bus,const char*path){
	ipcbus_result result={0};
	bool set_alarm=false;
	if(ipcbus_read_property(bus,path,"Capabilities",&result)<0){
		ipcbus_result_release(bus,&result);
		return false;
	}
	set_alarm=ipcbus_view_bool(ipcbus_view_get(result.value,"set_alarm"),&set_alarm)&&set_alarm;
	ipcbus_result_release(bus,&result);
	return set_alarm;
}

static int alarmd_rtc_path(int bus,const char*requested,char*path,size_t size){
	ipcbus_result result={0};
	if(requested&&requested[0]=='/'&&strcmp(requested,ALARMD_RTC_BUS_PATH)){
		if(strlen(requested)>=size)return ENAMETOOLONG;
		strlcpy(path,requested,size);
		return alarmd_rtc_can_set_alarm(bus,path)?0:EOPNOTSUPP;
	}
	alarmd_rtc_cursor*cursor=calloc(1,sizeof(*cursor));
	int r=ENODEV;
	if(!cursor)return ENOMEM;
	for(;;){
		ipcbus_writer request;
		ipcbus_result page={0};
		ipcbus_result_release(bus,&result);
		memset(&result,0,sizeof(result));
		ipcbus_writer_init(&request,NULL,0);
		ipcbus_write_map_begin(&request);
		if(cursor->generation){
			ipcbus_write_key(&request,"cursor");
			ipcbus_write_map_begin(&request);
			ipcbus_write_key(&request,"generation");
			ipcbus_write_int(&request,(int64_t)cursor->generation);
			ipcbus_write_key(&request,"path");
			ipcbus_write_string(&request,cursor->path);
			ipcbus_write_map_end(&request);
		}
		ipcbus_write_map_end(&request);
		r=request.error?request.error:
			ipcbus_call_method_writer(bus,"/kernel/rtc","ListPage",&request,&page);
		ipcbus_writer_fini(&request);
		if(r<0){ipcbus_result_release(bus,&page);break;}
		if(page.status<0){r=-page.status;ipcbus_result_release(bus,&page);break;}
		ipcbus_view rows=ipcbus_view_get(page.value,"entries");
		if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY){r=EBADMSG;ipcbus_result_release(bus,&page);break;}
		for(size_t index=0;index<ipcbus_view_count(rows);index++){
			ipcbus_view row=ipcbus_view_at(rows,index);
			const char*entry=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			if(!entry||!*entry||strncmp(entry,"/kernel/rtc/",strlen("/kernel/rtc/")))continue;
			if(!alarmd_rtc_can_set_alarm(bus,entry))continue;
			if(strlcpy(path,entry,size)>=size){r=ENAMETOOLONG;ipcbus_result_release(bus,&page);break;}
			r=0;
			ipcbus_result_release(bus,&page);
			goto out;
		}
		if(r==ENAMETOOLONG){ipcbus_result_release(bus,&page);break;}
		int64_t generation;
		ipcbus_view next=ipcbus_view_get(page.value,"next");
		const char*next_path=ipcbus_view_string(ipcbus_view_get(next,"path"),NULL);
		if(ipcbus_view_is_null(next))break;
		if(!ipcbus_view_int(ipcbus_view_get(next,"generation"),&generation)||generation<0||!next_path||
			!*next_path||strlen(next_path)>=sizeof(cursor->path)){r=EBADMSG;ipcbus_result_release(bus,&page);break;}
		cursor->generation=(uint64_t)generation;
		strlcpy(cursor->path,next_path,sizeof(cursor->path));
		ipcbus_result_release(bus,&page);
	}
	r=ENODEV;
out:
	ipcbus_result_release(bus,&result);
	free(cursor);
	return r;
}

static void alarmd_rtc_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	alarmd_service*service=userdata;
	int64_t unix_sec,generation=0;
	(void)bus,(void)subscription;
	if(!service)return;
	if(message->type==IPCBUS_MSG_LOST){
		(void)alarmd_service_report_error(service,EIO);
		(void)alarmd_service_tick(service);
		return;
	}
	if(message->type==IPCBUS_MSG_EVENT){
		(void)ipcbus_view_int(ipcbus_view_get(message->value,"generation"),&generation);
		int r=ipcbus_view_int(ipcbus_view_get(message->value,"unix_sec"),&unix_sec)?
			alarmd_service_alarm_event(service,unix_sec,(uint64_t)generation):
			alarmd_service_tick(service);
		(void)alarmd_service_report_error(service,r);
	}
}

static void alarmd_rtc_changed(int bus,int subscription,const ipcbus_message*message,void*userdata){
	alarmd_service*service=userdata;
	const char*field;
	(void)bus,(void)subscription;
	if(!service)return;
	if(message->type==IPCBUS_MSG_LOST){
		int r=alarmd_service_clock_changed(service);
		(void)alarmd_service_report_error(service,r);
		return;
	}
	if(message->type!=IPCBUS_MSG_EVENT||
		!(field=ipcbus_view_string(ipcbus_view_get(message->value,"field"),NULL))||
		strcmp(field,"time"))return;
	int r=alarmd_service_clock_changed(service);
	(void)alarmd_service_report_error(service,r);
}

int alarmd_rtc_open(alarmd_service*service,const char*path){
	alarmd_rtc*rtc;
	ipcbus_result result={0};
	int64_t instance;
	int r;
	if(!service||!path||path[0]!='/')return EINVAL;
	if(!(rtc=calloc(1,sizeof(*rtc))))return ENOMEM;
	rtc->bus=-1,rtc->subscription=-1,rtc->time_subscription=-1;
	rtc->instance=-1;
	if(strlen(path)>=sizeof(rtc->path)){free(rtc);return ENAMETOOLONG;}
	if((rtc->bus=ipcbus_create())<0){int r=errno?:EIO;free(rtc);return r;}
	r=alarmd_rtc_path(rtc->bus,path,rtc->path,sizeof(rtc->path));
	if(r){
		ipcbus_destroy(rtc->bus);
		free(rtc);
		return r;
	}
	if(ipcbus_read_property(rtc->bus,rtc->path,"Instance",&result)<0||
		!ipcbus_view_int(result.value,&instance)||instance<=0){
		int r=errno?:ENODATA;
		ipcbus_result_release(rtc->bus,&result);
		ipcbus_destroy(rtc->bus);
		free(rtc);
		return r;
	}
	ipcbus_result_release(rtc->bus,&result);
	rtc->instance=instance;
	rtc->subscription=ipcbus_subscribe(rtc->bus,rtc->path,"AlarmEvents",alarmd_rtc_event,service);
	if(rtc->subscription<0){int r=errno?:EIO;ipcbus_destroy(rtc->bus);free(rtc);return r;}
	rtc->time_subscription=ipcbus_subscribe(rtc->bus,rtc->path,"Changed",alarmd_rtc_changed,service);
	if(rtc->time_subscription<0){int r=errno?:EIO;ipcbus_close(rtc->subscription);ipcbus_destroy(rtc->bus);free(rtc);return r;}
	rtc->backend=(alarmd_backend){
		.set_alarm=alarmd_backend_rtc_set,
		.read_alarm=alarmd_backend_rtc_read,
		.read_time=alarmd_backend_rtc_time,
		.fd=alarmd_backend_rtc_fd,
		.poll=alarmd_backend_rtc_poll,
		.opaque=rtc,
	};
	service->backend_opaque=rtc;
	service->backend=&rtc->backend;
	return 0;
}

void alarmd_rtc_close(alarmd_service*service){
	alarmd_rtc*rtc;
	if(!service||!(rtc=service->backend_opaque))return;
	if(rtc->subscription>=0)ipcbus_close(rtc->subscription);
	if(rtc->time_subscription>=0)ipcbus_close(rtc->time_subscription);
	if(rtc->bus>=0)ipcbus_destroy(rtc->bus);
	free(rtc);
	service->backend_opaque=NULL;
	service->backend=NULL;
}

int alarmd_backend_rtc_set(void*opaque,bool enabled,int64_t unix_sec,
	uint64_t generation,uint64_t*applied){
	alarmd_rtc*rtc=opaque;
	ipcbus_writer writer;
	ipcbus_result result={0};
	int64_t replied=0;
	int r=0;
	if(!rtc||rtc->bus<0)return ENODEV;
	if(applied)*applied=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"instance");ipcbus_write_int(&writer,rtc->instance);
	ipcbus_write_key(&writer,"enabled");ipcbus_write_int(&writer,enabled?1:0);
	if(enabled){ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,unix_sec);}
	if(generation){ipcbus_write_key(&writer,"generation");
		ipcbus_write_int(&writer,MIN(generation,(uint64_t)INT64_MAX));}
	ipcbus_write_map_end(&writer);
	if(writer.error){r=writer.error;goto out;}
	if(ipcbus_call_method_writer(rtc->bus,rtc->path,"SetAlarm",&writer,&result)<0){r=errno?:EIO;goto out;}
	if(result.status<0)r=-result.status;
	else if(!ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&replied)||
		replied<0)r=EPROTO;
	else if(applied)*applied=(uint64_t)replied;
out:
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(rtc->bus,&result);
	return r;
}

int alarmd_backend_rtc_read(void*opaque,bool*enabled,bool*pending,int64_t*unix_sec){
	alarmd_rtc*rtc=opaque;
	ipcbus_result result={0};
	ipcbus_view value;
	int r=0;
	if(!rtc||rtc->bus<0||!enabled||!pending||!unix_sec)return EINVAL;
	if(ipcbus_read_property(rtc->bus,rtc->path,"Alarm",&result)<0)return errno?:EIO;
	value=result.value;
	if(!ipcbus_view_bool(ipcbus_view_get(value,"enabled"),enabled)||
		!ipcbus_view_bool(ipcbus_view_get(value,"pending"),pending)||
		!ipcbus_view_int(ipcbus_view_get(value,"unix_sec"),unix_sec))r=EPROTO;
	ipcbus_result_release(rtc->bus,&result);
	return r;
}

int alarmd_backend_rtc_time(void*opaque,int64_t*unix_sec){
	alarmd_rtc*rtc=opaque;
	ipcbus_result result={0};
	bool valid=false;
	int r=0;
	if(!rtc||rtc->bus<0||!unix_sec)return EINVAL;
	if(ipcbus_read_property(rtc->bus,rtc->path,"Time",&result)<0)
		return errno?:EIO;
	if(!ipcbus_view_bool(ipcbus_view_get(result.value,"valid"),&valid)||!valid)
		r=ENODATA;
	else if(!ipcbus_view_int(ipcbus_view_get(result.value,"unix_sec"),unix_sec))
		r=EPROTO;
	ipcbus_result_release(rtc->bus,&result);
	return r;
}

int alarmd_backend_rtc_fd(void*opaque){
	alarmd_rtc*rtc=opaque;
	return rtc?rtc->bus:-1;
}

int alarmd_backend_rtc_poll(void*opaque){
	alarmd_rtc*rtc=opaque;
	if(!rtc||rtc->bus<0)return EINVAL;
	return ipcbus_poll(rtc->bus,0);
}
