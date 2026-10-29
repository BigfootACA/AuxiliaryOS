/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"httpd-script-private.h"

static int serializable_result(script*state,ipcbus_result*reply,script_value*result){
	int status=reply->status;
	bool bad=reply->flags&IPCBUS_MSGF_ERROR;
	result->value=ipcbus_view_type(reply->value)?script_tree_import(reply->value):ipcbus_value_null();
	ipcbus_result_release(state->bus,reply);
	if(status<0||bad){errno=status<0&&status>=-4095?-status:EIO;return -1;}
	if(!result->value)return -1;
	if(!script_serializable(result->value,0)){errno=ENOTSUP;return -1;}
	return 0;
}

static int api_bus_call(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const char*path=NULL,*method=NULL;
	ipcbus_result reply={0};
	(void)count;
	if(!httpd_script_text(args[0].value,&path,NULL)||!httpd_script_text(args[1].value,&method,NULL)||
		!httpd_script_permission(context->route,path)){errno=EPERM;return -1;}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	if(ipcbus_call_method(state->bus,path,method,args[2].value,&reply)<0)return -1;
	return serializable_result(state,&reply,result);
}

static int api_bus_get(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const char*path=NULL,*property=NULL;
	ipcbus_result reply={0};
	(void)count;
	if(!httpd_script_text(args[0].value,&path,NULL)||!httpd_script_text(args[1].value,&property,NULL)||
		!httpd_script_permission(context->route,path)){errno=EPERM;return -1;}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	if(ipcbus_read_property(state->bus,path,property,&reply)<0)return -1;
	return serializable_result(state,&reply,result);
}

static int api_bus_set(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const char*path=NULL,*property=NULL;
	(void)count;(void)result;
	if(!httpd_script_text(args[0].value,&path,NULL)||!httpd_script_text(args[1].value,&property,NULL)||
		!httpd_script_permission(context->route,path)){errno=EPERM;return -1;}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	return ipcbus_write_property(state->bus,path,property,args[2].value);
}

static int api_bus_list(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const char*path=NULL;
	ipcbus_result reply={0};
	(void)count;
	if(!httpd_script_text(args[0].value,&path,NULL)||!httpd_script_permission(context->route,path)){
		errno=EPERM;return -1;
	}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	if(ipcbus_list(state->bus,path,&reply)<0)return -1;
	return serializable_result(state,&reply,result);
}

static const script_api call_api={"bus.call","ssv",'v',api_bus_call};
static const script_api get_api={"bus.get","ss",'v',api_bus_get};
static const script_api set_api={"bus.set","ssv",'-',api_bus_set};
static const script_api list_api={"bus.list","s",'v',api_bus_list};
USER_INITDATA(httpd_api_bus_call,USER_INITDATA_HTTPD_API,&call_api);
USER_INITDATA(httpd_api_bus_get,USER_INITDATA_HTTPD_API,&get_api);
USER_INITDATA(httpd_api_bus_set,USER_INITDATA_HTTPD_API,&set_api);
USER_INITDATA(httpd_api_bus_list,USER_INITDATA_HTTPD_API,&list_api);
