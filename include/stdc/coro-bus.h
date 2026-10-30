/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CORO_BUS_H
#define _CORO_BUS_H
#include<coro.h>
#include<ipcbus.h>

typedef struct coro_bus coro_bus;
typedef struct coro_bus_result{
	ipcbus_view value;
	ipcbus_fdset fds;
	int32_t numbers[IPCBUS_MAX_FDS];
	int32_t status;
	uint32_t flags;
	void*data;
	size_t size;
}coro_bus_result;
typedef int(*coro_method_fn)(const coro_bus_result*request,ipcbus_writer*reply,void*arg);

extern int coro_bus_create(coro_bus**out);
extern int coro_bus_number(coro_bus*bus);
extern int coro_bus_close(coro_bus*bus);
extern int coro_bus_call(coro_bus*bus,const char*path,const char*method,
	const ipcbus_value*args,coro_deadline deadline,coro_bus_result**out);
extern void coro_bus_result_release(coro_bus_result*result);
extern int coro_bus_diagnostics(coro_bus*bus,const char*path);
extern int coro_bus_serve(coro_bus*bus,coro_scope*scope,const char*path,const char*method,
	coro_method_fn fn,void*arg);
#endif
