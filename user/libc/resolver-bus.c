/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<netdb.h>
#include<signal.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus.h>
#include"resolver-private.h"

static int bus_failure(int error){
	errno=error;
	h_errno=error==ENOMEM?NO_RECOVERY:
		error==EAGAIN||error==ETIMEDOUT?TRY_AGAIN:NO_RECOVERY;
	return -1;
}

int resolver_bus_query(const char*name,int class_,int type,
	unsigned char*answer,int answer_length){
	ipcbus_result result={.timeout_ms=RESOLVER_BUS_TIMEOUT_MS};
	ipcbus_writer w;
	const void*packet;
	size_t length=0;
	int64_t rcode;
	int bus,r,saved;
	if(!name||!*name||!answer||answer_length<12){
		errno=EINVAL;
		h_errno=NO_RECOVERY;
		return -1;
	}
	if((bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MIN))<0)
		return bus_failure(errno);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"name");
	ipcbus_write_string(&w,name);
	ipcbus_write_key(&w,"class");
	ipcbus_write_int(&w,class_);
	ipcbus_write_key(&w,"type");
	ipcbus_write_int(&w,type);
	ipcbus_write_map_end(&w);
	r=ipcbus_call_method_writer(bus,RESOLVER_DNS_PATH,"Query",&w,&result);
	ipcbus_writer_fini(&w);
	if(r<0){saved=errno;goto fail;}
	if(result.status<0){saved=-result.status;goto fail;}
	if(!ipcbus_view_int(ipcbus_view_get(result.value,"rcode"),&rcode)){
		saved=EPROTO;goto fail;
	}
	if(!(packet=ipcbus_view_blob(ipcbus_view_get(result.value,"packet"),
	   &length))||length<12||length>(size_t)answer_length){
		saved=length>INT_MAX?EMSGSIZE:EPROTO;goto fail;
	}
	memcpy(answer,packet,length);
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	if(rcode==0){h_errno=0;return (int)length;}
	if(rcode==3){
		errno=ENOENT;
		h_errno=HOST_NOT_FOUND;
		return -1;
	}
	if(rcode==2){
		errno=EAGAIN;
		h_errno=TRY_AGAIN;
		return -1;
	}
	errno=EPROTO;
	h_errno=NO_RECOVERY;
	return -1;
fail:
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return bus_failure(saved);
}

int resolver_bus_config(int*configured4,int*configured6){
	ipcbus_result result={.timeout_ms=RESOLVER_BUS_TIMEOUT_MS};
	ipcbus_value*args=ipcbus_value_map();
	bool v4=false,v6=false;
	int bus,r,saved;
	if(!args)return -1;
	if((bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MIN))<0){
		ipcbus_value_free(args);
		return -1;
	}
	r=ipcbus_call_method(bus,RESOLVER_DNS_PATH,"GetConfig",args,&result);
	ipcbus_value_free(args);
	if(r<0||result.status<0){saved=r<0?errno:-result.status;goto fail;}
	(void)ipcbus_view_bool(ipcbus_view_get(result.value,"configured4"),&v4);
	(void)ipcbus_view_bool(ipcbus_view_get(result.value,"configured6"),&v6);
	if(configured4)*configured4=v4;
	if(configured6)*configured6=v6;
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return 0;
fail:
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	errno=saved;
	return -1;
}
