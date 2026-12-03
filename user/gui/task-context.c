/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/task-context.h>
#include<ipcbus.h>
#include<errno.h>
#include<string.h>

static void task_lease_done(int bus,int handle,const ipcbus_message*msg,void*opaque){
	(void)bus;(void)handle;(void)msg;(void)opaque;
}

int gui_task_bind(int bus,char task[GUI_TASK_ID_MAX]){
	ipcbus_result reply={.timeout_ms=1000};
	size_t length=0;
	int error=EACCES;
	int lease=ipcbus_call_method_async(bus,GUI_TASK_PATH,"Bind",NULL,-1,task_lease_done,NULL);
	if(lease<0)return -1;
	if(ipcbus_call_method(bus,GUI_TASK_PATH,"Identity",NULL,&reply)<0)error=errno;
	else if(reply.status<0)error=-reply.status;
	else{
		const char*id=ipcbus_view_string(reply.value,&length);
		if(id&&length&&length<GUI_TASK_ID_MAX&&!memchr(id,0,length)){
			memcpy(task,id,length);task[length]=0;error=0;
		}
	}
	ipcbus_result_release(bus,&reply);
	if(!error)return lease;
	ipcbus_close(lease);errno=error;return -1;
}
