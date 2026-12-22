/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-fuse-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include <kernel/ns/capable.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include"../../fs/fuse/fuse-private.h"
#include"../../ipc/ipcbus/ipcbus-private.h"

static unsigned passed,failed;
static uint64_t reply[8192];
static uint8_t request_data[4096]__attribute__((aligned(8)));
static uint8_t property_value[4096];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int call(ipcbus_kconn*conn,const char*path,const char*name,
	const void*request,size_t request_len,size_t*out_len){
	int32_t status=0;
	int r=selftest_wait_call(conn,path,name,request,request_len,reply,
		sizeof(reply),out_len,&status,0);
	return r?:status<0?-status:0;
}

static int call_as(const char *path, const char *name, const void *request,
		   size_t request_len, uint32_t uid, uint64_t caps,
		   size_t *out_len)
{
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=uid,.caps=caps};
	security_subject_capture(task_current(),&cred.security);
	int32_t status=0;
	task*t=task_current();
	ipcbus_kcall kc={.req=request,.req_len=request_len,.kreply=reply,
		.cap=sizeof(reply),.cred=&cred};
	kc.who.uid=uid;
	kc.who.ruid=uid;
	kc.who.caps=caps;
	kc.who.initial_user_namespace=true;
	if(t)kc.who.pid=kc.who.tgid=t->pid;
	int r=ipcbus_call_lookup(path,name,&cred,&m);
	if(!r){
		r=ipcbus_kmethod_invoke(m,&kc,&status);
		if(kc.stage==IPCBUS_REPLY_STAGED)
			ipcbus_kcall_reply_discard(&kc);
		if(kc.reply_nfiles){
			ipcbus_files_put(kc.reply_files,kc.reply_nfiles);
			kc.reply_nfiles=0;
		}
		ipcbus_method_put(m);
	}
	if(!r&&out_len)*out_len=kc.reply_len;
	return r?:status<0?-status:0;
}

static int finish(ipcbus_writer*w,const void**data,size_t*length){
	int r=w->error;
	if(!r)r=ipcbus_writer_finish(w,data,length);
	if(!r&&*length<=sizeof(request_data)){
		memcpy(request_data,*data,*length);
		*data=request_data;
	}else if(!r)r=EMSGSIZE;
	ipcbus_writer_fini(w);
	return r;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int write_limits(const char*path,uint32_t max_background,
	uint32_t threshold){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"max_background");
	ipcbus_write_int(&w,max_background);
	ipcbus_write_key(&w,"congestion_threshold");
	ipcbus_write_int(&w,threshold);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	return ipcbus_kproperty_write(path,"Limits",data,length,0,NULL);
}

static int abort_connection(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	return call(conn,path,"Abort",data,length,&length);
}

static int method_mode(const char*path,const char*name,uint32_t*mode){
	ipcbus_entry*entry=NULL;
	const ipcbus_perm*perm;
	int r=ipcbus_entry_get(IPCBUS_KIND_METHOD,path,name,false,&entry);
	if(r)return r;
	spinlock_lock(&entry->lock);
	perm=ipcbus_entry_perm_locked(entry);
	if(perm)*mode=perm->mode;
	else r=ENOENT;
	spinlock_unlock(&entry->lock);
	ipcbus_entry_put(entry);
	return r;
}

static int recv_changed(ipcbus_kconn*conn,uint32_t*max_background,
	uint32_t*threshold,bool*connected,bool*aborted){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<6;attempt++){
		r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type!=IPCBUS_MSG_EVENT){
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			continue;
		}
		ipcbus_view view=ipcbus_kconn_value(conn,&ent);
		int64_t number;
		r=!ipcbus_view_int(ipcbus_view_get(view,"max_background"),&number)?
			EBADMSG:0;
		if(!r)*max_background=(uint32_t)number;
		if(!r&&!ipcbus_view_int(ipcbus_view_get(view,
		   "congestion_threshold"),&number))r=EBADMSG;
		if(!r)*threshold=(uint32_t)number;
		if(!r&&!ipcbus_view_bool(ipcbus_view_get(view,"connected"),
		   connected))r=EBADMSG;
		if(!r&&!ipcbus_view_bool(ipcbus_view_get(view,"aborted"),aborted))
			r=EBADMSG;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		return r;
	}
	return EAGAIN;
}

static int fuse_selftest(void){
	fuse_connection_info info;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	file*dev=NULL;
	char path[160];
	ipcbus_view value;
	size_t count;
	int64_t number;
	uint32_t max_background=0,threshold=0;
	bool connected=false,aborted=false;
	int cleanup=0;
	passed=failed=0;
	if(!check(!file_open(NULL,&dev,"/dev/fuse",FILE_READ|FILE_WRITE),
	   "open a FUSE connection"))goto out;
	cleanup=1;
	if(!check((count=fuse_connection_inventory(&info,1))&&info.id,
	   "the connection registry lists the new connection"))goto out;
	if(snprintf(path,sizeof(path),"/kernel/fs/fuse/%llu",
	   (unsigned long long)info.id)>=(int)sizeof(path))goto out;
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	if(!check(!get(path,"Info",&value),"read FUSE Info"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"connection"),&number)&&
		number==(int64_t)info.id,"Info reports the connection id");
	check(ipcbus_view_int(ipcbus_view_get(value,"owner_uid"),&number)&&
		number==info.owner_uid,"Info reports the owner uid");
	check(ipcbus_view_count(ipcbus_view_get(value,"mounts"))==0,
		"an unmounted connection has no mounts");
	if(!check(!get(path,"State",&value),"read FUSE State"))goto out;
	check(ipcbus_view_bool(ipcbus_view_get(value,"connected"),&connected)&&
		connected&&
		ipcbus_view_bool(ipcbus_view_get(value,"aborted"),&aborted)&&
		!aborted,"a new connection is connected and not aborted");
	check(ipcbus_view_int(ipcbus_view_get(value,"waiting"),&number)&&
		number==0,"a new connection has no waiting requests");
	if(!check(!get(path,"Limits",&value),"read FUSE Limits"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"max_background"),&number)&&
		number==1024&&
		ipcbus_view_int(ipcbus_view_get(value,"congestion_threshold"),
		&number)&&number==768,"Limits start at their legacy defaults");
	check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&subscription),
		"subscribe to connection changes");
	check(!write_limits(path,16,12),"Limits accepts a valid reviewed write");
	check(!get(path,"Limits",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"max_background"),&number)&&
		number==16&&
		ipcbus_view_int(ipcbus_view_get(value,"congestion_threshold"),
		&number)&&number==12,"Limits reports the committed values");
	check(fuse_queue_has_space(0,1,0,false),
		"a zero congestion threshold admits an empty queue");
	check(!fuse_queue_has_space(1,1,0,false),
		"a zero congestion threshold still waits at max_background");
	check(!fuse_queue_has_space(1,1,1,false),
		"a nonzero congestion threshold keeps its strict boundary");
	check(fuse_queue_has_space(1,1,0,true),
		"an aborted FUSE connection wakes a full queue");
	check(!recv_changed(conn,&max_background,&threshold,&connected,&aborted)&&
		max_background==16&&threshold==12&&connected&&!aborted,
		"changing limits publishes private connection state");
	check(write_limits(path,4,5)==EINVAL,
		"Limits rejects a threshold above the maximum");
	check(write_limits(path,0,0)==EINVAL,
		"Limits rejects a zero maximum");
	check(write_limits(path,1025,0)==EINVAL,
		"Limits rejects a maximum above the queue bound");
	check(abort_connection(conn,path)==0,"Abort ends the connection");
	check(abort_connection(conn,path)==0,"Abort is idempotent");
	check(!get(path,"State",&value)&&
		ipcbus_view_bool(ipcbus_view_get(value,"aborted"),&aborted)&&
		aborted&&
		ipcbus_view_bool(ipcbus_view_get(value,"connected"),&connected)&&
		!connected,"aborted State is visible on the same object");
	file_unref(dev);dev=NULL;cleanup=0;
	check(get(path,"Info",&value)==ENOENT,
		"closing /dev/fuse withdraws the connection object");
	check(abort_connection(conn,path)==ENOENT,
		"a closed connection cannot be aborted");
	{
		file*owned=NULL;
		fuse_connection_info owned_info={0};
		uint32_t abort_mode=0;
		char owned_path[160];
		const void*data;
		size_t length, reply_length;
		uid_t saved_uid=task_current()->uid;
		ipcbus_writer w;
		sched_lock_acquire();
		task_current()->uid=4321;
		sched_lock_release();
		int opened=file_open(NULL,&owned,"/dev/fuse",
			FILE_READ|FILE_WRITE);
		sched_lock_acquire();
		task_current()->uid=saved_uid;
		sched_lock_release();
		if(check(!opened&&fuse_connection_inventory(&owned_info,1)&&
		   owned_info.owner_uid==4321,
		   "open a FUSE connection owned by an ordinary uid")){
			snprintf(owned_path,sizeof(owned_path),
				"/kernel/fs/fuse/%llu",
				(unsigned long long)owned_info.id);
			ipcbus_writer_init(&w,NULL,0);
			ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
			length=w.error;
			if(!length)length=ipcbus_writer_finish(&w,&data,
				&length);
			if (!length)
				check(call_as(owned_path, "Abort", data, length,
					      9999, 0, &reply_length) == EACCES,
				      "an unrelated uid cannot abort an ordinary user's connection");
			if(!length)
				check(!method_mode(owned_path,"Abort",&abort_mode)&&abort_mode==0700,
					"Abort stays owner-only at the IPCBUS permission layer");
			if (!length)
				check(call_as(owned_path, "Abort", data, length,
					      0, 1ULL << NS_CAP_IPC_OWNER,
					      &reply_length) == EACCES,
				      "root without CAP_SYS_ADMIN cannot abort another user's connection");
			if (!length)
				check(call_as(owned_path, "Abort", data, length,
					      9999, 1ULL << NS_CAP_SYS_ADMIN,
					      &reply_length) == EACCES,
				      "CAP_SYS_ADMIN alone does not pass the owner-only method");
			if (!length)
				check(call_as(owned_path, "Abort", data, length,
					      9999, 1ULL << NS_CAP_SYS_ADMIN | 1ULL << NS_CAP_IPC_OWNER,
					      &reply_length) == 0,
				      "CAP_SYS_ADMIN with IPC access can abort another user's connection");
			if (!length)
				check(call_as(owned_path, "Abort", data, length,
					      4321, 0, &reply_length) == 0,
				      "the non-root connection owner can execute Abort");
			ipcbus_writer_fini(&w);
		}
		if(owned)file_unref(owned);
	}
out:
	if(dev)file_unref(dev);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	(void)cleanup;
	log_info("IPCBUS FUSE self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_fuse_connections,"ipcbus-fuse",
	"IPCBUS FUSE connection discovery and control",
	fuse_selftest,SELFTEST_DEFAULT);
