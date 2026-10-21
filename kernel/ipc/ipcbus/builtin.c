/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The bus's own methods under /kernel/ipcbus:
 *
 *   Ping   answers with what it was sent: the bus is there, and a kernel
 *          method to measure the cost of a call against
 *   Stats  how many names, buses, calls, subscriptions, descriptors in
 *          flight, shared memory windows, properties and property values
 *          exist, a MAP of INTEGERs; a stress run checks they all come
 *          back once its processes exit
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

void ipcbus_stats_get(ipcbus_stats*stats){
	stats->entries=(uint32_t)ipcbus_entry_count();
	stats->conns=__atomic_load_n(&ipcbus_alive_conns,__ATOMIC_RELAXED);
	stats->calls=__atomic_load_n(&ipcbus_alive_calls,__ATOMIC_RELAXED);
	stats->subs=__atomic_load_n(&ipcbus_alive_subs,__ATOMIC_RELAXED);
	stats->files=(uint32_t)ipcbus_files_inflight();
	stats->windows=__atomic_load_n(&ipcbus_alive_windows,__ATOMIC_RELAXED);
	stats->properties=__atomic_load_n(&ipcbus_alive_properties,__ATOMIC_RELAXED);
	stats->values=__atomic_load_n(&ipcbus_alive_values,__ATOMIC_RELAXED);
}

static int stats(ipcbus_kcall*call,void*priv){
	uint64_t buf[IPCBUS_REPLY_INLINE/8];
	ipcbus_writer w;
	ipcbus_stats s;
	const void*data;
	size_t len;
	int r;
	(void)priv;
	ipcbus_stats_get(&s);
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"entries");
	ipcbus_write_int(&w,s.entries);
	ipcbus_write_key(&w,"conns");
	ipcbus_write_int(&w,s.conns);
	ipcbus_write_key(&w,"calls");
	ipcbus_write_int(&w,s.calls);
	ipcbus_write_key(&w,"subs");
	ipcbus_write_int(&w,s.subs);
	ipcbus_write_key(&w,"files");
	ipcbus_write_int(&w,s.files);
	ipcbus_write_key(&w,"windows");
	ipcbus_write_int(&w,s.windows);
	ipcbus_write_key(&w,"properties");
	ipcbus_write_int(&w,s.properties);
	ipcbus_write_key(&w,"values");
	ipcbus_write_int(&w,s.values);
	ipcbus_write_map_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&len))||(r=ipcbus_kcall_reply(call,data,len)))return -r;
	return 0;
}

static void ipcbus_builtin_init(void){
	ipcbus_kmethod*m;
	int r;
	ipcbus_pending_cache_init();
	if((r=ipcbus_kmethod_create("/kernel/ipcbus","Ping",ping,NULL,&m)))
		log_error("register /kernel/ipcbus Ping failed: %s",strerror(r));
	if((r=ipcbus_kmethod_create("/kernel/ipcbus","Stats",stats,NULL,&m)))
		log_error("register /kernel/ipcbus Stats failed: %s",strerror(r));
}

REGISTER_TASK_INIT(ipcbus_builtin_init);
