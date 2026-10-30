/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"httpd-script-private.h"
#include<conf.h>

static int api_conf_get(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const char*path=NULL;
	(void)count;
	if(!httpd_script_text(args[0].value,&path,NULL)||!httpd_script_permission(context->route,path)){
		errno=EPERM;return -1;
	}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	return conf_get(state->bus,CONF_NAMESPACE_SYSTEM,path,&result->value);
}

static int api_conf_set(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const char*path=NULL;
	(void)count;(void)result;
	if(!httpd_script_text(args[0].value,&path,NULL)||!httpd_script_permission(context->route,path)){
		errno=EPERM;return -1;
	}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	return conf_set(state->bus,CONF_NAMESPACE_SYSTEM,path,args[1].value);
}

static int api_conf_delete(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const char*path=NULL;
	(void)count;(void)result;
	if(!httpd_script_text(args[0].value,&path,NULL)||!httpd_script_permission(context->route,path)){
		errno=EPERM;return -1;
	}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	return conf_delete(state->bus,CONF_NAMESPACE_SYSTEM,path);
}

static const script_api get_api={"conf.get","s",'v',api_conf_get};
static const script_api set_api={"conf.set","sv",'-',api_conf_set};
static const script_api delete_api={"conf.delete","s",'-',api_conf_delete};
USER_INITDATA(httpd_api_conf_get,USER_INITDATA_HTTPD_API,&get_api);
USER_INITDATA(httpd_api_conf_set,USER_INITDATA_HTTPD_API,&set_api);
USER_INITDATA(httpd_api_conf_delete,USER_INITDATA_HTTPD_API,&delete_api);
