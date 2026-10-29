/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"httpd-script-private.h"

static int api_request(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	(void)args;(void)count;
	result->value=script_tree_clone(context->request);
	return result->value?0:-1;
}

static int api_response(script*state,script_value*args,size_t count,script_value*result){
	httpd_script_context*context=script_app_data(state);
	const ipcbus_value*status,*headers,*body;
	int64_t code=200;
	(void)count;(void)result;
	if(context->response){errno=EALREADY;return -1;}
	if(ipcbus_value_type(args[0].value)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	status=ipcbus_value_get(args[0].value,"status");
	if(status&&(!ipcbus_value_as_int(status,&code)||code<200||code>599)){errno=EINVAL;return -1;}
	headers=ipcbus_value_get(args[0].value,"headers");
	if(headers&&ipcbus_value_type(headers)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	body=ipcbus_value_get(args[0].value,"body");
	if(body){
		ipcbus_type type=ipcbus_value_type(body);
		if(type!=IPCBUS_TYPE_NULL&&type!=IPCBUS_TYPE_STRING&&type!=IPCBUS_TYPE_BLOB){
			errno=EINVAL;return -1;
		}
	}
	context->response=ipcbus_value_map();
	if(!context->response)return -1;
	if(ipcbus_value_set(context->response,"status",ipcbus_value_int(code))<0)goto fail;
	if(headers&&ipcbus_value_set(context->response,"headers",script_tree_clone(headers))<0)goto fail;
	if(body&&ipcbus_value_set(context->response,"body",script_tree_clone(body))<0)goto fail;
	return 0;
fail:
	ipcbus_value_free(context->response);context->response=NULL;return -1;
}

static const script_api request_api={"http.request","",'v',api_request};
static const script_api response_api={"http.response","v",'-',api_response};
USER_INITDATA(httpd_api_request,USER_INITDATA_HTTPD_API,&request_api);
USER_INITDATA(httpd_api_response,USER_INITDATA_HTTPD_API,&response_api);
