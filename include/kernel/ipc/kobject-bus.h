/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_IPC_KOBJECT_BUS_H
#define _KERNEL_IPC_KOBJECT_BUS_H
#include<kernel/ipc/ipcbus.h>

typedef struct kobject_bus kobject_bus;
typedef struct kobject_bus_property{
	const char*name;
	ipcbus_type type;
	unsigned id;
	/* 0 keeps the usual read-only or writable default for this property. */
	uint32_t mode;
	/* Owning group for mode-based access; zero keeps root ownership. */
	uint32_t gid;
	/* Publish metadata first; fetch values through the bounded reader. */
	bool lazy;
	/* Keep the version when a refresh produces the same value. */
	bool suppress_same;
	int(*get)(ipcbus_writer*w,void*data,unsigned id);
	/* A value for this caller, never cached across different callers. */
	int(*get_cred)(ipcbus_writer*w,const ipcbus_kread*read,void*data,unsigned id);
	/* State setters return 0, or a positive errno; actions use methods. */
	int(*set)(void*data,unsigned id,ipcbus_view value);
}kobject_bus_property;

typedef struct kobject_bus_method{
	const char*name;
	ipcbus_kmethod_fn call;
	uint32_t mode;
	uint32_t gid;
	uint32_t flags;
	gid_t group;
}kobject_bus_method;

typedef struct kobject_bus_desc{
	const kobject_bus_property*properties;
	size_t nproperties;
	const kobject_bus_method*methods;
	size_t nmethods;
	/* Changed is metadata; a restricted object keeps it root-only. */
	uint32_t changed_mode;
	bool system_only;
}kobject_bus_desc;

/* The owner serializes register/update/unregister, outside its state lock.
 * Unregister drains getters, setters and methods before the owner is freed. */
extern int kobject_bus_register(const char*path,const kobject_bus_desc*desc,void*data,kobject_bus**out);
extern void kobject_bus_unregister(kobject_bus*bus);
extern int kobject_bus_update(kobject_bus*bus,unsigned id);
/* A successful state commit queues failed Changed notifications for retry. */
extern int kobject_bus_set(kobject_bus*bus,unsigned id,ipcbus_writer*w);
extern int kobject_bus_read(kobject_bus*bus,unsigned id,const ipcbus_kread*read,ipcbus_writer*w);
extern bool kobject_bus_listening(kobject_bus*bus,unsigned id);
/* False only when nobody can be; takes no lock, for an interrupt handler. */
extern bool kobject_bus_maybe_listening(kobject_bus*bus,unsigned id);
#ifdef CONFIG_SELFTEST
extern void kobject_bus_test_locked(kobject_bus*bus,unsigned id,void(*fn)(void));
#endif
extern int kobject_bus_reply(ipcbus_kcall*call,ipcbus_writer*w);
extern int kobject_bus_path(char*out,size_t size,const char*prefix,const char*id);
#endif
