/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"alarmd.h"
#include<errno.h>
#include<time.h>
#include<string.h>
#include<stdlib.h>

typedef struct alarmd_rtc{
	alarmd_service*service;
	int bus;
	int subscription;
	int time_subscription;
	char requested[256];
	char path[256];
	int64_t instance;
	bool down;
	alarmd_backend backend;
}alarmd_rtc;

typedef struct alarmd_rtc_cursor{
	uint64_t generation;
	char path[256];
}alarmd_rtc_cursor;

static int alarmd_rtc_capabilities(int bus,const char*path,
	uint32_t*granularity,int64_t*range_min,int64_t*range_max,
	uint32_t*horizon){
	ipcbus_result result={0};
	bool set_alarm=false;
	uint32_t gran=1,ahead_sec=0;
	int64_t minimum=0,maximum=ALARMD_RTC_MAX_SEC,number;
	int r=0;
	if(ipcbus_read_property(bus,path,"Capabilities",&result)<0){
		r=errno?:EIO;
		goto out;
	}
	if(!ipcbus_view_bool(ipcbus_view_get(result.value,"set_alarm"),&set_alarm)||
		!set_alarm){
		r=EOPNOTSUPP;
		goto out;
	}
	ipcbus_view value=ipcbus_view_get(result.value,"granularity_sec");
	if(value.at){
		if(!ipcbus_view_int(value,&number)||number<=0||number>UINT32_MAX){
			r=EPROTO;
			goto out;
		}
		gran=(uint32_t)number;
	}
	value=ipcbus_view_get(result.value,"range_min_sec");
	if(value.at){
		if(!ipcbus_view_int(value,&number)||number<0){
			r=EPROTO;
			goto out;
		}
		minimum=number;
	}
	value=ipcbus_view_get(result.value,"range_max_sec");
	if(value.at){
		if(!ipcbus_view_int(value,&number)||number<0){
			r=EPROTO;
			goto out;
		}
		maximum=number;
	}
	value=ipcbus_view_get(result.value,"horizon_sec");
	if(value.at){
		if(!ipcbus_view_int(value,&number)||number<0||number>UINT32_MAX){
			r=EPROTO;
			goto out;
		}
		ahead_sec=(uint32_t)number;
	}
	if(maximum>ALARMD_RTC_MAX_SEC)maximum=ALARMD_RTC_MAX_SEC;
	if(minimum>maximum){
		r=EPROTO;
		goto out;
	}
	if(granularity)*granularity=gran;
	if(range_min)*range_min=minimum;
	if(range_max)*range_max=maximum;
	if(horizon)*horizon=ahead_sec;
out:
	ipcbus_result_release(bus,&result);
	return r;
}

static int alarmd_rtc_path(int bus,const char*requested,char*path,size_t size){
	ipcbus_result result={0};
	if(requested&&requested[0]=='/'&&strcmp(requested,ALARMD_RTC_BUS_PATH)){
		if(strlen(requested)>=size)return ENAMETOOLONG;
		strlcpy(path,requested,size);
		return alarmd_rtc_capabilities(bus,path,NULL,NULL,NULL,NULL);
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
			if(alarmd_rtc_capabilities(bus,entry,NULL,NULL,NULL,NULL))continue;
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

static bool alarmd_rtc_is_transport_error(int error){
	return error==ENODEV||error==ENOTCONN||error==ECONNRESET||
		error==EPIPE||error==ESTALE||error==EBADF;
}

static void alarmd_rtc_handle_error(alarmd_rtc*rtc,int error){
	if(!rtc||!rtc->service||!error)return;
	if(rtc->service->rtc_permanent)return;
	if(alarmd_rtc_is_transport_error(error)){
		rtc->down=true;
		alarmd_service_request_recover(rtc->service);
	}else if(error!=ERANGE&&error!=EINVAL&&error!=EOPNOTSUPP&&
		error!=EPERM&&error!=EACCES){
		alarmd_service_note_transient(rtc->service,error);
	}
}

static void alarmd_rtc_handle_service_error(alarmd_service*service,int error){
	alarmd_rtc*rtc=service?service->backend_opaque:NULL;
	alarmd_rtc_handle_error(rtc,error);
}

static void alarmd_rtc_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	alarmd_service*service=userdata;
	int64_t unix_sec,generation=0;
	int r;
	(void)bus,(void)subscription;
	if(!service)return;
	if(message->type==IPCBUS_MSG_LOST){
		r=alarmd_service_tick(service);
		if(r)alarmd_rtc_handle_service_error(service,r);
		return;
	}
	if(message->type==IPCBUS_MSG_HANGUP){
		alarmd_rtc_handle_service_error(service,ENODEV);
		return;
	}
	if(message->type==IPCBUS_MSG_UP){
		alarmd_rtc*rtc=service->backend_opaque;
		if(rtc&&rtc->down)alarmd_service_request_recover(service);
		return;
	}
	if(message->type==IPCBUS_MSG_EVENT){
		ipcbus_view value=ipcbus_view_get(message->value,"unix_sec");
		if(!value.at)return;
		(void)ipcbus_view_int(ipcbus_view_get(message->value,"generation"),&generation);
		r=ipcbus_view_int(value,&unix_sec)?
			alarmd_service_alarm_event(service,unix_sec,(uint64_t)generation):0;
		if(r)alarmd_rtc_handle_service_error(service,r);
	}
}

static void alarmd_rtc_changed(int bus,int subscription,const ipcbus_message*message,void*userdata){
	alarmd_service*service=userdata;
	const char*field;
	int r;
	(void)bus,(void)subscription;
	if(!service)return;
	if(message->type==IPCBUS_MSG_LOST){
		r=alarmd_service_clock_changed(service);
		if(r)alarmd_rtc_handle_service_error(service,r);
		return;
	}
	if(message->type==IPCBUS_MSG_HANGUP){
		alarmd_rtc_handle_service_error(service,ENODEV);
		return;
	}
	if(message->type==IPCBUS_MSG_UP){
		alarmd_rtc*rtc=service->backend_opaque;
		if(rtc&&rtc->down)alarmd_service_request_recover(service);
		return;
	}
	if(message->type!=IPCBUS_MSG_EVENT||
		!(field=ipcbus_view_string(ipcbus_view_get(message->value,"field"),NULL))||
		strcmp(field,"time"))return;
	r=alarmd_service_clock_changed(service);
	if(r)alarmd_rtc_handle_service_error(service,r);
}

static int alarmd_rtc_connect(alarmd_rtc*rtc){
	ipcbus_result result={0};
	uint32_t granularity=1,horizon=0;
	int64_t instance,range_min=0,range_max=ALARMD_RTC_MAX_SEC;
	int r;
	if(rtc->subscription>=0){ipcbus_close(rtc->subscription);rtc->subscription=-1;}
	if(rtc->time_subscription>=0){ipcbus_close(rtc->time_subscription);rtc->time_subscription=-1;}
	if(rtc->bus>=0){ipcbus_destroy(rtc->bus);rtc->bus=-1;}
	rtc->instance=-1;
	rtc->path[0]=0;
	rtc->down=false;
	if((rtc->bus=ipcbus_create())<0){rtc->bus=-1;return errno?:EIO;}
	if((r=alarmd_rtc_path(rtc->bus,rtc->requested,rtc->path,sizeof(rtc->path))))goto fail;
	if((r=alarmd_rtc_capabilities(rtc->bus,rtc->path,
		&granularity,&range_min,&range_max,&horizon)))goto fail;
	if(ipcbus_read_property(rtc->bus,rtc->path,"Instance",&result)<0){
		r=errno?:EIO;
		goto fail;
	}
	if(!ipcbus_view_int(result.value,&instance)||instance<=0)r=EPROTO;
	ipcbus_result_release(rtc->bus,&result);
	if(r)goto fail;
	rtc->instance=instance;
	rtc->service->rtc_granularity_sec=granularity;
	rtc->service->rtc_range_min_sec=range_min;
	rtc->service->rtc_range_max_sec=range_max;
	rtc->service->rtc_horizon_sec=horizon;
	rtc->subscription=ipcbus_subscribe(rtc->bus,rtc->path,"AlarmEvents",
		alarmd_rtc_event,rtc->service);
	if(rtc->subscription<0){r=errno?:EIO;goto fail;}
	rtc->time_subscription=ipcbus_subscribe(rtc->bus,rtc->path,"Changed",
		alarmd_rtc_changed,rtc->service);
	if(rtc->time_subscription<0){r=errno?:EIO;goto fail;}
	if((r=alarmd_service_refresh_capabilities(rtc->service)))goto fail;
	return 0;
fail:
	ipcbus_result_release(rtc->bus,&result);
	if(rtc->subscription>=0){ipcbus_close(rtc->subscription);rtc->subscription=-1;}
	if(rtc->time_subscription>=0){ipcbus_close(rtc->time_subscription);rtc->time_subscription=-1;}
	if(rtc->bus>=0){ipcbus_destroy(rtc->bus);rtc->bus=-1;}
	return r;
}

static int alarmd_backend_rtc_recover(void*opaque){
	alarmd_rtc*rtc=opaque;
	if(!rtc||!rtc->service)return ENODEV;
	return alarmd_rtc_connect(rtc);
}

int alarmd_rtc_open(alarmd_service*service,const char*path){
	alarmd_rtc*rtc;
	int r;
	if(!service||!path||path[0]!='/')return EINVAL;
	if(!(rtc=calloc(1,sizeof(*rtc))))return ENOMEM;
	if(strlen(path)>=sizeof(rtc->requested)){free(rtc);return ENAMETOOLONG;}
	rtc->service=service;
	rtc->bus=-1,rtc->subscription=-1,rtc->time_subscription=-1;
	rtc->instance=-1;
	strlcpy(rtc->requested,path,sizeof(rtc->requested));
	if((r=alarmd_rtc_connect(rtc))){free(rtc);return r;}
	rtc->backend=(alarmd_backend){
		.set_alarm=alarmd_backend_rtc_set,
		.read_alarm=alarmd_backend_rtc_read,
		.read_time=alarmd_backend_rtc_time,
		.fd=alarmd_backend_rtc_fd,
		.poll=alarmd_backend_rtc_poll,
		.recover=alarmd_backend_rtc_recover,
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
	if(r)alarmd_rtc_handle_error(rtc,r);
	return r;
}

int alarmd_backend_rtc_read(void*opaque,bool*enabled,bool*pending,int64_t*unix_sec){
	alarmd_rtc*rtc=opaque;
	ipcbus_result result={0};
	ipcbus_view value;
	int r=0;
	if(!rtc||!enabled||!pending||!unix_sec)return EINVAL;
	if(rtc->bus<0)return ENODEV;
	if(ipcbus_read_property(rtc->bus,rtc->path,"Alarm",&result)<0){
		r=errno?:EIO;
		alarmd_rtc_handle_error(rtc,r);
		return r;
	}
	value=result.value;
	if(!ipcbus_view_bool(ipcbus_view_get(value,"enabled"),enabled)||
		!ipcbus_view_bool(ipcbus_view_get(value,"pending"),pending))r=EPROTO;
	else if(!ipcbus_view_get(value,"unix_sec").at)*unix_sec=0;
	else if(!ipcbus_view_int(ipcbus_view_get(value,"unix_sec"),unix_sec))r=EPROTO;
	ipcbus_result_release(rtc->bus,&result);
	if(r)alarmd_rtc_handle_error(rtc,r);
	return r;
}

int alarmd_backend_rtc_time(void*opaque,int64_t*unix_sec){
	alarmd_rtc*rtc=opaque;
	ipcbus_result result={0};
	bool valid=false;
	int r=0;
	if(!rtc||!unix_sec)return EINVAL;
	if(rtc->bus<0)return ENODEV;
	if(ipcbus_read_property(rtc->bus,rtc->path,"Time",&result)<0){
		r=errno?:EIO;
		alarmd_rtc_handle_error(rtc,r);
		return r;
	}
	if(!ipcbus_view_bool(ipcbus_view_get(result.value,"valid"),&valid)||!valid)
		r=ENODATA;
	else if(!ipcbus_view_int(ipcbus_view_get(result.value,"unix_sec"),unix_sec))
		r=EPROTO;
	ipcbus_result_release(rtc->bus,&result);
	if(r)alarmd_rtc_handle_error(rtc,r);
	return r;
}

int alarmd_backend_rtc_fd(void*opaque){
	alarmd_rtc*rtc=opaque;
	return rtc?rtc->bus:-1;
}

int alarmd_backend_rtc_poll(void*opaque){
	alarmd_rtc*rtc=opaque;
	if(!rtc)return EINVAL;
	if(rtc->bus<0)return ENODEV;
	return ipcbus_poll(rtc->bus,0);
}
