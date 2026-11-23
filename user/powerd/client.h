/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef POWER_CLIENT_H
#define POWER_CLIENT_H
#include<errno.h>
#include<ipcbus.h>

static inline int power_list(int bus,const char*root,bool devices,ipcbus_result*res){
	if(ipcbus_call_method(bus,root,devices?"Devfreq":"Policies",NULL,res)<0)return errno;
	return res->status<0?-res->status:ipcbus_view_type(res->value)!=IPCBUS_TYPE_ARRAY?EPROTO:0;
}

static inline int power_set(int bus,const char*root,bool devices,const char*id,const char*governor,int64_t low,int64_t high){
	ipcbus_writer w;
	ipcbus_result result={0};
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_string(&w,id);
	ipcbus_write_key(&w,"class");ipcbus_write_string(&w,devices?"device":"cpu");
	ipcbus_write_key(&w,"value");
	if(governor)ipcbus_write_string(&w,governor);
	else{
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"min_hz");ipcbus_write_int(&w,low);
		ipcbus_write_key(&w,"max_hz");ipcbus_write_int(&w,high);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	int e=w.error;
	if(!e)e=ipcbus_call_method_writer(bus,root,governor?"SetGovernor":"SetLimits",&w,&result)<0?errno:
		result.status<0?-result.status:0;
	ipcbus_writer_fini(&w);
	ipcbus_result_release(bus,&result);
	return e;
}
#endif
