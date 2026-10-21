/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The bus's own method: /kernel/ipcbus Ping answers with what it was sent.
 * It tells a program the bus is there, and gives it a kernel method to
 * measure the cost of a call against.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

static int ping(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	int r;
	(void)priv;
	if((r=ipcbus_kcall_reply(call,request.at,ipcbus_view_size(request))))return -r;
	return 0;
}

static void ipcbus_builtin_init(void){
	ipcbus_kmethod*m;
	int r;
	ipcbus_pending_cache_init();
	r=ipcbus_kmethod_create("/kernel/ipcbus","Ping",ping,NULL,&m);
	if(r)log_error("register /kernel/ipcbus Ping failed: %s",strerror(r));
}

REGISTER_TASK_INIT(ipcbus_builtin_init);
