/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"httpd-script-private.h"

static int api_log(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const char*tag=NULL,*message=NULL;
	int64_t level;
	(void)count;(void)result;
	if(!ipcbus_value_as_int(args[0].value,&level)||level<0||level>AUX_LOG_VERBOSE||
		!httpd_script_text(args[1].value,&tag,NULL)||!httpd_script_text(args[2].value,&message,NULL)||
		!httpd_script_permission(context->route,"/system/log")){errno=EPERM;return -1;}
	return aux_log((int)level,tag,"%s",message);
}

static const script_api log_api={"log","iss",'-',api_log};
USER_INITDATA(httpd_api_log,USER_INITDATA_HTTPD_API,&log_api);
