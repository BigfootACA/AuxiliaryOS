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
 *   List   the channels, methods and properties there are, under
 *          {"prefix": STRING} if asked, "/" otherwise: an ARRAY of MAPs
 *          {"path", "name", "kind": IPCBUS_OBJ_*, "pid", "uid" and "bus"
 *          of their owner, 0 for the kernel, and "description" if they have
 *          one}, in no particular order; the status is how many
 *   Properties
 *          every property right at {"path": STRING}, a MAP of their names
 *          and values, which never shows part of a write of several; the
 *          status is how many
 *   Policy who may make names where, see policy.c. From root,
 *          {"prefix": STRING, "uid": INTEGER, "gid": INTEGER} gives a
 *          prefix to a user, and a group's members if gid is there, and
 *          {"prefix": STRING, "remove": true} takes it back. The answer is
 *          every rule, an ARRAY of {"prefix", "uid", "gid"}; the status is
 *          how many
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

// the object of e for List, e->lock held: false when there is none, only subscribers
static bool listed_locked(ipcbus_entry*e,ipcbus_sender*owner,ipcbus_pvalue**desc){
	if(e->ch){
		*owner=e->ch->owner;
		*desc=ipcbus_pvalue_get(e->ch->desc);
	}else if(e->m){
		*owner=e->m->owner;
		*desc=ipcbus_pvalue_get(e->m->desc);
	}else if(e->prop){
		*owner=e->prop->owner;
		*desc=ipcbus_pvalue_get(e->prop->desc);
	}else return false;
	return true;
}

static void write_listed(ipcbus_writer*w,const ipcbus_entry*e,const ipcbus_sender*owner,const ipcbus_pvalue*desc){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"path");
	ipcbus_write_string(w,e->key);
	ipcbus_write_key(w,"name");
	ipcbus_write_string(w,e->name);
	ipcbus_write_key(w,"kind");
	ipcbus_write_int(w,e->kind);
	ipcbus_write_key(w,"pid");
	ipcbus_write_int(w,owner->pid);
	ipcbus_write_key(w,"uid");
	ipcbus_write_int(w,owner->uid);
	ipcbus_write_key(w,"bus");
	ipcbus_write_int(w,(int64_t)owner->bus);
	if(desc){
		ipcbus_write_key(w,"description");
		ipcbus_write_view(w,ipcbus_view_root(desc->data,desc->len,NULL));
	}
	ipcbus_write_map_end(w);
}

static int list_names(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_entry**found=NULL;
	const char*prefix="/";
	size_t cap=0,n,total,len;
	const void*data;
	ipcbus_writer w;
	int r,count=0;
	(void)priv;
	if(request.at&&!ipcbus_view_is_null(request)){
		ipcbus_view at=ipcbus_view_get(request,"prefix");
		if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
		if(at.at&&!(prefix=ipcbus_view_string(at,NULL)))return -EINVAL;
	}
	if(ipcbus_check_path(prefix))return -EINVAL;
	// as many as there are, once there is room for them all
	while((n=ipcbus_entry_collect(prefix,found,cap,&total)),total>cap){
		while(n)ipcbus_entry_put(found[--n]);
		free(found);
		cap=total+16;
		if(!(found=malloc(cap*sizeof(*found))))return -ENOMEM;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<n;i++){
		ipcbus_entry*e=found[i];
		ipcbus_pvalue*desc=NULL;
		ipcbus_sender owner;
		bool live;
		spinlock_lock(&e->lock);
		live=listed_locked(e,&owner,&desc);
		spinlock_unlock(&e->lock);
		if(live){
			write_listed(&w,e,&owner,desc);
			count++;
		}
		ipcbus_pvalue_put(desc);
		ipcbus_entry_put(e);
	}
	free(found);
	ipcbus_write_array_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r?-r:count;
}

static int properties(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*path=NULL;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r,count=0;
	(void)priv;
	if(ipcbus_view_type(request)==IPCBUS_TYPE_MAP)path=ipcbus_view_string(ipcbus_view_get(request,"path"),NULL);
	if(!path||ipcbus_check_path(path))return -EINVAL;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(!(r=ipcbus_property_read_path(path,&w,&count))){
		ipcbus_write_map_end(&w);
		if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	}
	ipcbus_writer_fini(&w);
	return r?-r:count;
}

static int policy(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*prefix=NULL;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r=0,n;
	(void)priv;
	if(ipcbus_view_type(request)==IPCBUS_TYPE_MAP)prefix=ipcbus_view_string(ipcbus_view_get(request,"prefix"),NULL);
	if(prefix){
		bool remove=false;
		int64_t uid=-1,gid=-1;
		if(call->who.uid)return -EPERM;
		(void)ipcbus_view_bool(ipcbus_view_get(request,"remove"),&remove);
		if(remove)r=ipcbus_policy_remove(prefix);
		else if(!ipcbus_view_int(ipcbus_view_get(request,"uid"),&uid)||uid<0||uid>UINT32_MAX)r=EINVAL;
		else{
			(void)ipcbus_view_int(ipcbus_view_get(request,"gid"),&gid);
			r=ipcbus_policy_set(prefix,(uint32_t)uid,gid);
		}
		if(r)return -r;
	}
	ipcbus_writer_init(&w,NULL,0);
	if((n=ipcbus_policy_write(&w))>=0&&!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	if(n<0)return n;
	return r?-r:n;
}

static void ipcbus_builtin_init(void){
	ipcbus_kmethod*m;
	int r;
	ipcbus_pending_cache_init();
	if((r=ipcbus_kmethod_create("/kernel/ipcbus","Ping",ping,NULL,&m)))
		log_error("register /kernel/ipcbus Ping failed: %s",strerror(r));
	if((r=ipcbus_kmethod_create("/kernel/ipcbus","Stats",stats,NULL,&m)))
		log_error("register /kernel/ipcbus Stats failed: %s",strerror(r));
	if((r=ipcbus_kmethod_create("/kernel/ipcbus","List",list_names,NULL,&m)))
		log_error("register /kernel/ipcbus List failed: %s",strerror(r));
	if((r=ipcbus_kmethod_create("/kernel/ipcbus","Properties",properties,NULL,&m)))
		log_error("register /kernel/ipcbus Properties failed: %s",strerror(r));
	if((r=ipcbus_kmethod_create("/kernel/ipcbus","Policy",policy,NULL,&m)))
		log_error("register /kernel/ipcbus Policy failed: %s",strerror(r));
}

REGISTER_TASK_INIT(ipcbus_builtin_init);
