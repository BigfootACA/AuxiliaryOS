/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "log-object"
#include<defines.h>
#include<errno.h>
#include<sys/stat.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/boot.h>
#include<kernel/core/initdata.h>
#include<kernel/core/dyndbg.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/kobject-bus.h>
#include <kernel/ns/capable.h>
#include<kernel/task/poll.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include "log-private.h"

#define LOG_OBJECT_PATH "/kernel/log"
#define LOG_READ_RECORDS 64
#define LOG_REPLY_BYTES (768U*1024U)

enum{
	LOG_PROP_STATE,LOG_PROP_LEVEL,LOG_PROP_CAPABILITIES,
};

typedef struct log_follow{
	uint64_t cursor;
	uint32_t uid;
}log_follow;

static kobject_bus*log_bus;
static bool log_state_pending;
static void log_update_workfn(work_struct*work);
static DECLARE_DELAYED_WORK(log_update_work,log_update_workfn);

static int log_write_state(ipcbus_writer*w){
	log_state state;
	log_state_get(&state);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"oldest_sequence");ipcbus_write_int(w,state.oldest_sequence);
	ipcbus_write_key(w,"next_sequence");ipcbus_write_int(w,state.next_sequence);
	ipcbus_write_key(w,"dropped_records");ipcbus_write_int(w,state.dropped_records);
	ipcbus_write_key(w,"capacity_bytes");ipcbus_write_int(w,state.capacity_bytes);
	ipcbus_write_map_end(w);
	return 0;
}

static int log_write_level(ipcbus_writer*w){
	return ipcbus_write_int(w,log_level_get());
}

static int log_set_level(void*data,unsigned id,ipcbus_view value){
	int64_t level;
	(void)data;
	if(id!=LOG_PROP_LEVEL)return EINVAL;
	if(!ipcbus_view_int(value,&level))return EINVAL;
	if(level<LOG_EMERG||level>LOG_VERBOSE)return ERANGE;
	return log_level_set((log_level)level);
}

static int log_write_capabilities(ipcbus_writer*w){
	static const char*const caps[]={"log","dyndbg"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"read");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(caps);i++)ipcbus_write_string(w,caps[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"follow");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(caps);i++)ipcbus_write_string(w,caps[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"write");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(caps);i++)ipcbus_write_string(w,caps[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"clear");ipcbus_write_string(w,"admin");
	ipcbus_write_key(w,"max_record_bytes");ipcbus_write_int(w,LOG_LINE_MAX);
	ipcbus_write_key(w,"max_read_records");ipcbus_write_int(w,LOG_READ_RECORDS);
	ipcbus_write_key(w,"follow_framing");ipcbus_write_string(w,"kmsg-text");
	ipcbus_write_map_end(w);
	return 0;
}

static int log_property_read(ipcbus_writer*w,const ipcbus_kread*read,void*data,unsigned id){
	(void)read;(void)data;
	switch(id){
		case LOG_PROP_STATE:return log_write_state(w);
		case LOG_PROP_LEVEL:return log_write_level(w);
		case LOG_PROP_CAPABILITIES:return log_write_capabilities(w);
		default:return ENOENT;
	}
}

static int parse_request(ipcbus_kcall*call,const char**allowed,size_t count,
	ipcbus_view*request
){
	ipcbus_view req=ipcbus_kcall_request(call);
	if(!req.at||ipcbus_view_is_null(req)){
		*request=(ipcbus_view){0};
		return 0;
	}
	if(ipcbus_view_type(req)!=IPCBUS_TYPE_MAP)return EINVAL;
	for(size_t i=0;i<ipcbus_view_count(req);i++){
		const char*key=ipcbus_view_key_at(req,i,NULL);
		bool known=false;
		for(size_t j=0;key&&j<count;j++)
			if(!strcmp(key,allowed[j])){known=true;break;}
		if(!known)return EINVAL;
	}
	*request=req;
	return 0;
}

static int request_u64(ipcbus_view request,const char*key,
	uint64_t*value,bool*set,bool required
){
	ipcbus_view field=ipcbus_view_get(request,key);
	int64_t number;
	if(!field.at){
		if(!required)return 0;
		return EINVAL;
	}
	if(!ipcbus_view_int(field,&number))return EINVAL;
	if(number<0)return ERANGE;
	*value=(uint64_t)number;
	if(set)*set=true;
	return 0;
}

static int append_record(const log_record_info*record,void*priv){
	ipcbus_writer*w=priv;
	if(w->len>=LOG_REPLY_BYTES)return 1;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sequence");ipcbus_write_int(w,record->sequence);
	ipcbus_write_key(w,"monotonic_ns");ipcbus_write_int(w,record->monotonic_ns);
	ipcbus_write_key(w,"facility");ipcbus_write_int(w,record->facility);
	ipcbus_write_key(w,"level");ipcbus_write_int(w,record->level);
	ipcbus_write_key(w,"flags");ipcbus_write_array_begin(w);
	if(record->flags&LOG_RECORD_FLAG_AUTHENTICATED)
		ipcbus_write_string(w,"authenticated");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"message");ipcbus_write_blob(w,record->message,record->length);
	ipcbus_write_key(w,"fields");ipcbus_write_map_begin(w);
	if(record->flags&LOG_RECORD_FLAG_AUTHENTICATED){
		char number[32];
		snprintf(number,sizeof(number),"%u",record->uid);
		ipcbus_write_key(w,"uid");ipcbus_write_string(w,number);
		snprintf(number,sizeof(number),"%d",(int)record->pid);
		ipcbus_write_key(w,"pid");ipcbus_write_string(w,number);
	}
	ipcbus_write_map_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int log_read_method(ipcbus_kcall*call,void*data){
	static const char*allowed[]={"after","limit"};
	ipcbus_view request;
	uint64_t after=0,lost=0;
	size_t count=0,skipped=0;
	bool have_after=false;
	(void)data;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYSLOG))
		return -EACCES;
	int r=parse_request(call,allowed,ARRAY_SIZE(allowed),&request);
	if(r)return -r;
	if((r=request_u64(request,"after",&after,&have_after,false)))return -r;
	ipcbus_view limit=ipcbus_view_get(request,"limit");
	int64_t records_limit=LOG_READ_RECORDS;
	if(limit.at){
		if(!ipcbus_view_int(limit,&records_limit))return -EINVAL;
		if(records_limit<1||records_limit>LOG_READ_RECORDS)return -ERANGE;
	}
	log_state state={0};
	log_state_get(&state);
	ipcbus_writer out;
	ipcbus_writer_init(&out,NULL,0);
	ipcbus_write_map_begin(&out);
	ipcbus_write_key(&out,"oldest");ipcbus_write_int(&out,state.oldest_sequence);
	ipcbus_write_key(&out,"next");ipcbus_write_int(&out,state.next_sequence);
	ipcbus_write_key(&out,"records");ipcbus_write_array_begin(&out);
	r=log_records_after(after,have_after,(size_t)records_limit,
		append_record,&out,&count,&skipped,&state);
	ipcbus_write_array_end(&out);
	if(r==1)r=0;
	if(r&&r!=EOVERFLOW){
		ipcbus_writer_fini(&out);
		return -r;
	}
	if(r==EOVERFLOW)lost=skipped;
	ipcbus_write_key(&out,"lost");ipcbus_write_int(&out,lost);
	ipcbus_write_map_end(&out);
	int reply_result=kobject_bus_reply(call,&out);
	ipcbus_writer_fini(&out);
	if(reply_result)return -reply_result;
	return r==EOVERFLOW?-EOVERFLOW:0;
}

static bool follow_allowed(log_follow*follow){
	task*t=task_current();
	return follow &&
	       (!t || t->euid == follow->uid || task_capable(t, NS_CAP_SYSLOG));
}

static int log_follow_close(file*fo){
	if(fo){
		free(fo->private);
		fo->private=NULL;
	}
	return 0;
}

static int log_follow_read(file*fo,void*buff,size_t len,size_t*reads,
	off_t*pos){
	log_follow*follow=fo?fo->private:NULL;
	char*line;
	size_t size,got=0;
	int r;
	if(unlikely(!follow||!buff||!reads))RET(EINVAL);
	(void)pos;
	*reads=0;
	if(!follow_allowed(follow))RET(EACCES);
	if(!len)return 0;
	size=MIN(len,(size_t)LOG_LINE_MAX);
	if(unlikely(!(line=malloc(size))))RET(ENOMEM);
	for(;;){
		uint64_t cursor=follow->cursor;
		got=0;
		r=log_read_record(&cursor,line,size,&got);
		follow->cursor=cursor;
		if(r!=EAGAIN||has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled())break;
		if(unlikely((r=task_msleep_interruptible(10))!=0))break;
		if(!follow_allowed(follow)){r=EACCES;break;}
	}
	if(!r){
		memcpy(buff,line,got);
		*reads=got;
	}
	free(line);
	return r;
}

static uint32_t log_follow_poll(file*fo,poll_table*table){
	log_follow*follow=fo?fo->private:NULL;
	if(!follow||!follow_allowed(follow))return POLLERR;
	return log_poll(fo,follow->cursor,table);
}

static const file_operations log_follow_ops={
	.close=log_follow_close,
	.read=log_follow_read,
	.poll=log_follow_poll,
};

file*log_follow_file_new(uint64_t after,bool have_after,uint32_t uid){
	log_follow*follow;
	file*fo;
	uint64_t cursor;
	int r=log_cursor_after_sequence(after,have_after,&cursor);
	if(r){errno=r;return NULL;}
	if(!(follow=malloc(sizeof(*follow))))return NULL;
	if(!(fo=file_new())){free(follow);return NULL;}
	*follow=(log_follow){.cursor=cursor,.uid=uid};
	strlcpy(fo->name,"kernel-log-follow",sizeof(fo->name));
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR;
	fo->flags=FILE_READ;
	fo->private=follow;
	fo->ops=&log_follow_ops;
	return fo;
}

static int log_follow_method(ipcbus_kcall*call,void*data){
	static const char*allowed[]={"after"};
	ipcbus_view request;
	uint64_t after=0;
	bool have_after=false;
	(void)data;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYSLOG))
		return -EACCES;
	int r=parse_request(call,allowed,ARRAY_SIZE(allowed),&request);
	if(r)return -r;
	if((r=request_u64(request,"after",&after,&have_after,false)))return -r;
	uid_t uid;
	ipcbus_kcall_creds(call,&uid,NULL);
	file*stream=log_follow_file_new(after,have_after,uid);
	if(!stream)return -(errno?:ENOMEM);
	ipcbus_writer w;
	const void*value;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_fd(&w,0);
	r=ipcbus_writer_finish(&w,&value,&len);
	if(!r)r=ipcbus_kcall_reply_files(call,value,len,&stream,1);
	ipcbus_writer_fini(&w);
	file_unref(stream);
	return r?-r:0;
}

static int log_write_method(ipcbus_kcall*call,void*data){
	static const char*allowed[]={"facility","level","message"};
	ipcbus_view request;
	uint64_t facility=0,level=0;
	(void)data;
	int r=parse_request(call,allowed,ARRAY_SIZE(allowed),&request);
	if(r)return -r;
	if((r=request_u64(request,"facility",&facility,NULL,true)))return -r;
	if((r=request_u64(request,"level",&level,NULL,true)))return -r;
	if(facility>23||level>LOG_VERBOSE)return -ERANGE;
	ipcbus_view message=ipcbus_view_get(request,"message");
	const void*text;
	size_t len;
	if(ipcbus_view_type(message)==IPCBUS_TYPE_STRING){
		const char*string=ipcbus_view_string(message,&len);
		text=string;
	}else if(ipcbus_view_type(message)==IPCBUS_TYPE_BLOB)
		text=ipcbus_view_blob(message,&len);
	else return -EINVAL;
	if(!text||!len||len>LOG_LINE_MAX-129U)return -EINVAL;
	uid_t uid;
	pid_t pid;
	ipcbus_kcall_creds(call,&uid,NULL);
	ipcbus_kcall_sender(call,&pid,NULL,NULL);
	uint64_t sequence=0;
	if((r=log_write_record((uint32_t)facility,(log_level)level,
		text,len,uid,pid,&sequence)))return -r;
	if(boot_serial_ramoops_trace_enabled())log_flush_try();
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");ipcbus_write_int(&w,sequence);
	ipcbus_write_map_end(&w);
	r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int log_dyndbg_read_method(ipcbus_kcall*call,void*data){
	static const char*allowed[]={"offset","limit","generation"};
	ipcbus_view request;
	uint64_t offset=0,limit=IPCBUS_LIST_PAGE_MAX;
	dyndbg_generation_t generation=0;
	(void)data;
	int r=parse_request(call,allowed,ARRAY_SIZE(allowed),&request);
	if(r)return -r;
	if((r=request_u64(request,"offset",&offset,NULL,false)))return -r;
	if((r=request_u64(request,"limit",&limit,NULL,false)))return -r;
	if((r=request_u64(request,"generation",&generation,NULL,false)))return -r;
	if(limit<1||limit>IPCBUS_LIST_PAGE_MAX||offset>SIZE_MAX)return -ERANGE;
	ipcbus_writer out;
	ipcbus_writer_init(&out,NULL,0);
	ipcbus_write_map_begin(&out);
	ipcbus_write_key(&out,"offset");ipcbus_write_int(&out,(int64_t)offset);
	ipcbus_write_key(&out,"entries");ipcbus_write_array_begin(&out);
	size_t total=0,written=0;
	dyndbg_generation_t current_generation=0;
	r=dyndbg_write_page(&out,(size_t)offset,(size_t)limit,&total,&written,
		generation,&current_generation);
	if (!r)
		r = ipcbus_write_array_end(&out);
	if (!r) {
		r = ipcbus_write_key(&out, "generation");
		if (!r)
			r = ipcbus_write_int(&out, (int64_t)current_generation);
	}
	if (!r) {
		r = ipcbus_write_key(&out, "total");
		if (!r)
			r = ipcbus_write_int(&out, (int64_t)total);
		if (!r)
			r = ipcbus_write_key(&out, "next");
		if (!r) {
			if (offset + written < total)
				r = ipcbus_write_int(&out,
						    (int64_t)(offset + written));
			else
				r = ipcbus_write_null(&out);
		}
		if (!r)
			r = ipcbus_write_map_end(&out);
		if (!r && out.len > IPCBUS_LIST_PAGE_BYTES)
			r = EMSGSIZE;
		if (!r)
			r = kobject_bus_reply(call, &out);
	}
	ipcbus_writer_fini(&out);
	return r?-r:0;
}

static int log_dyndbg_write_method(ipcbus_kcall*call,void*data){
	static const char*allowed[]={"query"};
	ipcbus_view request;
	size_t length,changed;
	(void)data;
	int r=parse_request(call,allowed,ARRAY_SIZE(allowed),&request);
	if(r)return -r;
	ipcbus_view value=ipcbus_view_get(request,"query");
	const char*query=ipcbus_view_string(value,&length);
	if(!query||!length||length>=IPCBUS_PROPERTY_MAX||memchr(query,0,length))return -EINVAL;
	if((r=dyndbg_apply(query,length,&changed)))return -r;
	log_info("dyndbg: %zu sites changed", changed);
	log_debug("dyndbg: query %s", query);
	ipcbus_writer out;
	ipcbus_writer_init(&out,NULL,0);
	ipcbus_write_map_begin(&out);
	ipcbus_write_key(&out,"changed");ipcbus_write_int(&out,(int64_t)changed);
	ipcbus_write_map_end(&out);
	r=kobject_bus_reply(call,&out);
	ipcbus_writer_fini(&out);
	return r?-r:0;
}

static int log_clear_method(ipcbus_kcall*call,void*data){
	static const char*allowed[]={"through"};
	ipcbus_view request;
	uint64_t through;
	(void)data;
	int r=parse_request(call,allowed,ARRAY_SIZE(allowed),&request);
	if(r)return -r;
	if((r=request_u64(request,"through",&through,NULL,true)))return -r;
	(void)through;
	return -EOPNOTSUPP;
}

static void log_update_workfn(work_struct*work){
	(void)work;
	__atomic_store_n(&log_state_pending,false,__ATOMIC_RELEASE);
	if(log_bus&&kobject_bus_listening(log_bus,LOG_PROP_STATE))(void)kobject_bus_update(log_bus,LOG_PROP_STATE);
}

/* Interrupt handlers log too: who listens, which takes locks, is for the work to see. */
static void log_state_changed(void*priv){
	(void)priv;
	if(!log_bus||!kobject_bus_maybe_listening(log_bus,LOG_PROP_STATE))return;
	if(!__atomic_exchange_n(&log_state_pending,true,__ATOMIC_ACQ_REL))
		(void)queue_delayed_work(system_wq,&log_update_work,0);
}

#ifdef CONFIG_SELFTEST
void log_test_state_locked(void(*fn)(void)){
	kobject_bus_test_locked(log_bus,LOG_PROP_STATE,fn);
}
#endif

static const kobject_bus_property log_properties[]={
	{.name="State",.type=IPCBUS_TYPE_MAP,.id=LOG_PROP_STATE,.mode=0400,
		.lazy=true,.get_cred=log_property_read},
	{.name="Level",.type=IPCBUS_TYPE_INTEGER,.id=LOG_PROP_LEVEL,.mode=0400,
		.lazy=true,.get_cred=log_property_read,.set=log_set_level},
	{.name="Capabilities",.type=IPCBUS_TYPE_MAP,.id=LOG_PROP_CAPABILITIES,.mode=0400,
		.lazy=true,.get_cred=log_property_read},
};
static const kobject_bus_method log_methods[]={
	{.name="Read",.call=log_read_method,.mode=0500,.group=0},
	{.name="Follow",.call=log_follow_method,.mode=0500,.group=0},
	{.name="Write",.call=log_write_method,.mode=0500,.group=0},
	{.name="Clear",.call=log_clear_method,.mode=0500,.group=0},
	{.name="ReadDynamicDebug",.call=log_dyndbg_read_method,.mode=0500,.group=0},
	{.name="SetDynamicDebug",.call=log_dyndbg_write_method,.mode=0500,.group=0},
};
static const kobject_bus_desc log_desc={
	.properties=log_properties,.nproperties=ARRAY_SIZE(log_properties),
	.methods=log_methods,.nmethods=ARRAY_SIZE(log_methods),
	.changed_mode=0400,
};

static void log_object_init(void){
	int r=kobject_bus_register(LOG_OBJECT_PATH,&log_desc,NULL,&log_bus);
	if(r){
		log_error("log object: %s",strerror(r));
		log_bus=NULL;
		return;
	}
	for(unsigned i=0;i<ARRAY_SIZE(log_properties);i++)
		(void)kobject_bus_update(log_bus,log_properties[i].id);
	log_state_observer(log_state_changed,NULL);
}
REGISTER_TASK_INIT(log_object_init);
