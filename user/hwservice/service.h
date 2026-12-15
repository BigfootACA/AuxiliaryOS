/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef HW_SERVICE_H
#define HW_SERVICE_H
#include<errno.h>
#include<stdint.h>
#include<ipcbus.h>
#include<sys/prctl.h>

typedef struct hw_service{
	int bus,backend;
}hw_service;

int hw_serve(int(*publish)(hw_service*));
int hw_method(hw_service*s,const char*path,const char*name,mode_t mode,ipcbus_method_cb cb,void*data);
int hw_reply(int bus,ipcbus_call*call,int rc,ipcbus_result*result);
int hw_call(int bus,ipcbus_call*call,const ipcbus_message*message,
	const char*path,const char*name,ipcbus_view args);
int hw_read(int bus,ipcbus_call*call,const ipcbus_message*message,
	const char*path,const char*name);
int hw_subject(const ipcbus_message*message,const char*unit);
int32_t deviced_firmware(int,ipcbus_call*,const ipcbus_message*,void*);
int32_t usbd_ports(int,ipcbus_call*,const ipcbus_message*,void*);
#endif
