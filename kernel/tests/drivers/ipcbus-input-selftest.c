/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-input-test"
#define INPUT_TEST_FF_SESSION_LIMIT 4U
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/input-stream.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/capable.h>
#include<kernel/task/perm.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/input-ipcbus.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/video/kiosk-guard.h>
#include<aux/permissions.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include"../ipc/role-creds.h"

static unsigned passed,failed;
static uint64_t reply[16384];
static size_t reply_len;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

typedef struct input_test_user{
	ipcbus_kconn*conn;
	uid_t uid;
	gid_t gid;
	gid_t groups[4];
	uint32_t ngroups;
	pid_t pid;
}input_test_user;

static input_test_user test_users[4];
static unsigned test_user_count;
static input_handler input_handler_pressure[64];
static unsigned input_handler_pressure_count;

static bool input_handler_pressure_match(input_dev*dev,void*opaque){
	(void)dev;(void)opaque;
	return false;
}

static void input_handler_pressure_event(input_dev*dev,unsigned type,
	unsigned code,int value,void*opaque){
	(void)dev;(void)type;(void)code;(void)value;(void)opaque;
}

static int input_handler_pressure_fill(void){
	while(input_handler_pressure_count<ARRAY_SIZE(input_handler_pressure)){
		input_handler*handler=&input_handler_pressure[input_handler_pressure_count];
		*handler=(input_handler){
			.match=input_handler_pressure_match,
			.event=input_handler_pressure_event,
		};
		int r=input_register_handler(handler);
		if(r==ENOSPC)return 0;
		if(r)return r;
		input_handler_pressure_count++;
	}
	return 0;
}

static void input_handler_pressure_clear(void){
	while(input_handler_pressure_count){
		input_handler*handler=
			&input_handler_pressure[--input_handler_pressure_count];
		(void)input_unregister_handler(handler);
		memset(handler,0,sizeof(*handler));
	}
}

static input_test_user*test_user_create(uid_t uid,gid_t gid,
	const gid_t*groups,uint32_t ngroups){
	input_test_user*user;
	if(test_user_count>=ARRAY_SIZE(test_users)||
	   ngroups>ARRAY_SIZE(test_users[0].groups))return NULL;
	user=&test_users[test_user_count];
	memset(user,0,sizeof(*user));
	user->uid=uid;user->gid=gid;user->pid=6000+(pid_t)test_user_count;
	user->ngroups=ngroups;
	if(ngroups)memcpy(user->groups,groups,ngroups*sizeof(user->groups[0]));
	if(ipcbus_kconn_create(0,&user->conn)<0){user->conn=NULL;return NULL;}
	test_user_count++;
	return user;
}

static const input_test_user*test_user_for(const ipcbus_kconn*conn){
	for(unsigned i=0;i<test_user_count;i++)
		if(test_users[i].conn==conn)return &test_users[i];
	return NULL;
}

static void test_users_destroy(void){
	for(unsigned i=0;i<test_user_count;i++)
		if(test_users[i].conn)ipcbus_kconn_destroy(test_users[i].conn);
	memset(test_users,0,sizeof(test_users));
	test_user_count=0;
}

static __attribute__((noinline)) int user_call(
	const input_test_user*user,const char*path,const char*name,
	const void*request,size_t request_len,size_t*out_len){
	uint64_t bus=user->conn->id;
	pid_t pid=user->pid;
	perm_cred cred;
	ipcbus_kread read;
	ipcbus_kcall call;
	ipcbus_method*method=NULL;
	int32_t status=0;
	int r;
	perm_cred_current(&cred);
	cred.uid=user->uid;cred.gid=user->gid;cred.ngroups=user->ngroups;
	if(user->ngroups)memcpy(cred.groups,user->groups,
		user->ngroups*sizeof(cred.groups[0]));
	cred.caps=0;cred.bus=bus;cred.role=AUX_ROLE_NONE;
	cred.unit[0]=0;cred.role_unit[0]=0;
	read=(ipcbus_kread){.uid=user->uid,.gid=user->gid,.pid=pid,.tgid=pid,
		.ngroups=user->ngroups,.bus=bus,.kernel=false};
	if(user->ngroups)memcpy(read.groups,user->groups,
		user->ngroups*sizeof(read.groups[0]));
	if((r=ipcbus_call_lookup(path,name,&cred,&method)))return r;
	call=(ipcbus_kcall){
		.req=request,.req_len=request_len,
		.who={.bus=bus,.uid=user->uid,.gid=user->gid,.pid=pid,.tgid=pid,
			.ngroups=user->ngroups},
		.kreply=reply,.cap=sizeof(reply),.caller=user->conn,
		.cred=&cred,.read=&read,
	};
	if(user->ngroups)memcpy(call.who.groups,user->groups,
		user->ngroups*sizeof(call.who.groups[0]));
	r=ipcbus_kmethod_invoke(method,&call,&status);
	if(call.stage==IPCBUS_REPLY_STAGED)ipcbus_kcall_reply_discard(&call);
	if(call.reply_nfiles){
		ipcbus_files_put(call.reply_files,call.reply_nfiles);
		call.reply_nfiles=0;
	}
	ipcbus_method_put(method);
	reply_len=call.reply_len;
	if(out_len)*out_len=call.reply_len;
	if(r)return r;
	return status<0?-status:0;
}

static int lookup_method(const char*path,const char*name,uid_t uid,uint64_t caps){
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=uid,.caps=caps};
	security_subject_capture(NULL,&cred.security);
	int r=ipcbus_call_lookup(path,name,&cred,&m);
	if(!r)ipcbus_method_put(m);
	return r;
}

static __attribute__((noinline)) int call(ipcbus_kconn*conn,const char*path,
	const char*name,
	const void*request,size_t request_len,size_t*out_len){
	const input_test_user*user=test_user_for(conn);
	int32_t status=0;
	int r;
	if(user)return user_call(user,path,name,request,request_len,out_len);
	r=selftest_wait_call(conn,path,name,request,request_len,reply,
		sizeof(reply),out_len,&status,0);
	if(out_len)reply_len=*out_len;
	return r?:status<0?-status:0;
}

static uint8_t request_data[8192]__attribute__((aligned(8)));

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

static uint64_t property_value[2048];

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int empty_call(ipcbus_kconn*conn,const char*path,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,name,data,length,&length);
	return r;
}

static int list_mode(const char*path,const char*name,unsigned kind,
	unsigned*mode){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(NULL,"/bus","List",data,length,&length);
	if(r)return r;
	ipcbus_view rows=ipcbus_view_root(reply,reply_len,NULL);
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		const char*row_path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*row_name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t row_kind,row_mode;
		if(!row_path||!row_name||strcmp(row_path,path)||
		   strcmp(row_name,name))continue;
		if(!ipcbus_view_int(ipcbus_view_get(row,"kind"),&row_kind)||
		   !ipcbus_view_int(ipcbus_view_get(row,"mode"),&row_mode))return EBADMSG;
		if((unsigned)row_kind!=kind)return ENOENT;
		*mode=(unsigned)row_mode;
		return 0;
	}
	return ENOENT;
}

static __attribute__((noinline)) bool acl_denies_outside_uid(const char*path){
	struct{
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[5];
	}acl={
		.header={.a_version=POSIX_ACL_XATTR_VERSION},
		.entries={
			{ACL_USER_OBJ,ACL_READ|ACL_WRITE,ACL_UNDEFINED_ID},
			{ACL_USER,ACL_EXECUTE,1234},
			{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
			{ACL_MASK,ACL_EXECUTE,ACL_UNDEFINED_ID},
			{ACL_OTHER,0,ACL_UNDEFINED_ID},
		},
	};
	ipcbus_perm original;
	uint8_t saved_acl[sizeof(struct posix_acl_xattr_header)+
		PERM_ACL_MAX*sizeof(struct posix_acl_xattr_entry)];
	size_t saved_acl_len=0;
	ipcbus_method*method=NULL;
	bool allowed,denied;
	int restore;
	int r=ipcbus_call_lookup(path,"Open",NULL,&method);
	if(r)return false;
	ipcbus_perm_copy(method->entry,&method->perm,&original);
	if(original.acl){
		saved_acl_len=perm_acl_size(original.acl);
		perm_acl_write(original.acl,&original.mode,saved_acl);
	}
	r=ipcbus_perm_change(method->entry,&method->perm,NULL,IPCBUS_PERM_ACL,
		0,0,0,&acl,sizeof(acl));
	allowed=!r&&!lookup_method(path,"Open",1234,0);
	denied=lookup_method(path,"Open",1235,0)==EACCES;
	restore=ipcbus_perm_change(method->entry,&method->perm,NULL,
		IPCBUS_PERM_OWNER|IPCBUS_PERM_GROUP|IPCBUS_PERM_ACL|IPCBUS_PERM_MODE,
		original.uid,original.gid,original.mode,
		saved_acl_len?saved_acl:NULL,saved_acl_len);
	ipcbus_perm_fini(&original);
	ipcbus_method_put(method);
	return allowed&&denied&&!restore&&
		!lookup_method(path,"Open",0,1ULL<<NS_CAP_IPC_OWNER);
}

typedef struct input_event_row{
	int64_t sequence,type,code,value;
	uint64_t timestamp_ns;
	bool clocked,synthetic;
}input_event_row;

static int recv_event(ipcbus_kconn*conn,input_event_row*out){
	for(unsigned attempt=0;attempt<16;attempt++){
		struct ipcbus_recv_ent ent;
		size_t got=0;
		int r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type==IPCBUS_MSG_EVENT){
			ipcbus_view view=ipcbus_kconn_value(conn,&ent);
			ipcbus_view clock=ipcbus_view_get(view,"clock");
			ipcbus_view stamp=clock.at?ipcbus_view_get(view,"timestamp_ns"):
				ipcbus_view_get(view,"monotonic_ns");
			int64_t timestamp=0;
			r=!ipcbus_view_int(ipcbus_view_get(view,"sequence"),&out->sequence)||
			   !ipcbus_view_int(ipcbus_view_get(view,"type"),&out->type)||
			   !ipcbus_view_int(ipcbus_view_get(view,"code"),&out->code)||
			   !ipcbus_view_int(ipcbus_view_get(view,"value"),&out->value)||
				   !ipcbus_view_bool(ipcbus_view_get(view,"synthetic"),
					&out->synthetic)||
			   !ipcbus_view_int(stamp,&timestamp)?EBADMSG:0;
			out->clocked=clock.at;
			out->timestamp_ns=(uint64_t)timestamp;
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			return r;
		}
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
	}
	return EAGAIN;
}

static void drain(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t got;
	while(!ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&got)&&got){
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
	}
}

static bool no_input_event(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t count=0;
	for(;;){
		int r=ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&count);
		if(r==EAGAIN||!count)return true;
		if(r)return false;
		if(ent.type==IPCBUS_MSG_EVENT)return false;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&count);
		}
	}
}

static bool receive_one_event(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t count=0;
	int r=selftest_wait_recv(conn,NULL,0,&ent,1,&count);
	if(r||!count)return false;
	if(ent.off!=IPCBUS_OFF_NONE){
		uint32_t handle=ent.handle;
		(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&count);
	}
	return ent.type==IPCBUS_MSG_EVENT;
}

static void kiosk_channel_revoke_behavior_test(void){
	ipcbus_kconn*sync=NULL,*held=NULL;
	ipcbus_ksub*sync_sub=NULL,*held_sub=NULL;
	ipcbus_kchannel*channel=NULL;
	int r;
	if(cmdline_lookup("kiosk_guard_behavior_test")<0)return;
	r=ipcbus_kchannel_create("/kernel/input","kiosk-revoke",&channel);
	check(!r,"create a production IPCBUS channel for revoke testing");
	if(r)return;
	check(!ipcbus_kconn_create(0,&sync)&&!ipcbus_kconn_create(0,&held),
		"create independent prefix queue observers");
	if(!sync||!held)goto out;
	check(!ipcbus_kconn_subscribe_ex(sync,"/kernel/input",NULL,
		IPCBUS_REG_PREFIX,10,&sync_sub)&&
		!ipcbus_kconn_subscribe_ex(held,"/kernel/input",NULL,
		IPCBUS_REG_PREFIX,11,&held_sub),
		"subscribe both observers to the channel prefix");
	if(!sync_sub||!held_sub)goto out;
	drain(sync);drain(held);
	check(!ipcbus_kchannel_send(channel,NULL,0),
		"send a production channel event before revoke");
	check(receive_one_event(sync),
		"one observer receives the event before revoke");
	check(!no_input_event(held),
		"the second observer retains the event until revoke");
	ipcbus_kchannel_destroy(channel);
	channel=NULL;
	check(no_input_event(held),
		"channel destruction clears prefix queues before returning");
out:
	if(sync_sub)ipcbus_ksub_destroy(sync_sub);
	if(held_sub)ipcbus_ksub_destroy(held_sub);
	if(sync)ipcbus_kconn_destroy(sync);
	if(held)ipcbus_kconn_destroy(held);
	if(channel)ipcbus_kchannel_destroy(channel);
}

static int find_object(input_dev*dev,char*path,size_t size){
	input_record*records;
	size_t written=0,total=0;
	int r;
	if((r=input_inventory_snapshot(NULL,0,&written,&total))&&r!=ENOSPC)return r;
	if(!total)return ENOENT;
	if(!(records=malloc(total*sizeof(*records))))return ENOMEM;
	r=input_inventory_snapshot(records,total,&written,&total);
	if(!r||r==ENOSPC){
		r=ENOENT;
		for(size_t i=0;i<written;i++)if(!strcmp(records[i].name,dev->name)){
			if(snprintf(path,size,"/kernel/input/%llu",
			   (unsigned long long)records[i].id)>=(int)size)r=ENAMETOOLONG;
			else r=0;
			break;
		}
	}
	free(records);
	return r;
}

static int open_session(ipcbus_kconn*conn,const char*path,char*out,
	size_t size){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"Open",data,length,&length)))return r;
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	const char*created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	int64_t instance;
	if(!created||strlen(created)>=size)return ENAMETOOLONG;
	if(!ipcbus_view_int(ipcbus_view_get(root,"instance"),&instance)||instance<=0)
		return EBADMSG;
	strcpy(out,created);
	return 0;
}

static int snapshot(ipcbus_kconn*conn,const char*path,const char*name,
	ipcbus_view*out){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,name);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"Snapshot",data,length,&length)))return r;
	*out=ipcbus_view_root(reply,reply_len,NULL);
	return 0;
}

static bool array_has(ipcbus_view array,int64_t wanted){
	for(size_t i=0;i<ipcbus_view_count(array);i++){
		int64_t value;
		if(ipcbus_view_int(ipcbus_view_at(array,i),&value)&&value==wanted)
			return true;
	}
	return false;
}

static bool string_array_has(ipcbus_view array,const char*wanted){
	for(size_t i=0;i<ipcbus_view_count(array);i++){
		const char*value=ipcbus_view_string(ipcbus_view_at(array,i),NULL);
		if(value&&!strcmp(value,wanted))return true;
	}
	return false;
}

static int configuration(const char*path,const char*clock,int type,int code,
	bool filtered){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int32_t status=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"clock");ipcbus_write_string(&w,clock);
	ipcbus_write_key(&w,"event_masks");ipcbus_write_array_begin(&w);
	if(filtered){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"type");ipcbus_write_int(&w,type);
		ipcbus_write_key(&w,"codes");ipcbus_write_array_begin(&w);
		ipcbus_write_int(&w,code);
		ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	r=ipcbus_kproperty_write(path,"Configuration",data,length,0,&status);
	return r?:status<0?-status:0;
}

static int grab(ipcbus_kconn*conn,const char*path,bool exclusive){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"exclusive");ipcbus_write_bool(&w,exclusive);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Grab",data,length,&length);
	return r;
}

static int inject(ipcbus_kconn*conn,const char*path,int type,int code,
	int value){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"events");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,type);
	ipcbus_write_key(&w,"code");ipcbus_write_int(&w,code);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Inject",data,length,&length);
	return r;
}

struct touch_event{int type,code,value;};

static int inject_many(ipcbus_kconn*conn,const char*path,
	const struct touch_event*events,size_t count){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"events");ipcbus_write_array_begin(&w);
	for(size_t i=0;i<count;i++){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"type");ipcbus_write_int(&w,events[i].type);
		ipcbus_write_key(&w,"code");ipcbus_write_int(&w,events[i].code);
		ipcbus_write_key(&w,"value");ipcbus_write_int(&w,events[i].value);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Inject",data,length,&length);
	return r;
}

static int resync(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"types");ipcbus_write_array_begin(&w);
	ipcbus_write_int(&w,EV_KEY);ipcbus_write_int(&w,EV_ABS);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Resync",data,length,&length);
	return r;
}

static int set_keycode(ipcbus_kconn*conn,const char*path,int64_t index,
	int64_t scan,bool have_index,bool have_scan,int64_t keycode){
	uint8_t scancode[4]={(uint8_t)scan,0,0,0};
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(have_index){ipcbus_write_key(&w,"index");ipcbus_write_int(&w,index);}
	if(have_scan){
		ipcbus_write_key(&w,"scancode");
		ipcbus_write_blob(&w,scancode,4);
	}
	ipcbus_write_key(&w,"keycode");ipcbus_write_int(&w,keycode);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"SetKeycode",data,length,&length);
	return r;
}

static int set_axis(ipcbus_kconn*conn,const char*path,int code,int value,
	int minimum,int maximum){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"code");ipcbus_write_int(&w,code);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_key(&w,"min");ipcbus_write_int(&w,minimum);
	ipcbus_write_key(&w,"max");ipcbus_write_int(&w,maximum);
	ipcbus_write_key(&w,"fuzz");ipcbus_write_int(&w,2);
	ipcbus_write_key(&w,"flat");ipcbus_write_int(&w,3);
	ipcbus_write_key(&w,"resolution");ipcbus_write_int(&w,4);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"SetAxis",data,length,&length);
	return r;
}

static int set_repeat(ipcbus_kconn*conn,const char*path,int delay,int period){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"delay_ms");ipcbus_write_int(&w,delay);
	ipcbus_write_key(&w,"period_ms");ipcbus_write_int(&w,period);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"SetRepeat",data,length,&length);
	return r;
}

static unsigned ff_uploads,ff_plays,ff_erases;
static int ff_last_id=-1,ff_last_value,ff_play_error,ff_erase_error;
static int ff_upload_error;
static unsigned ff_last_type,ff_last_length,ff_last_delay;
static int ff_last_strong,ff_last_weak;

static int ff_upload(input_dev*dev,input_ff_effect*effect,
	const input_ff_effect*old){
	(void)dev;(void)old;
	ff_last_type=effect->type;
	ff_last_length=effect->replay.length;
	ff_last_delay=effect->replay.delay;
	ff_last_strong=effect->u.rumble.strong_magnitude;
	ff_last_weak=effect->u.rumble.weak_magnitude;
	ff_uploads++;
	return ff_upload_error;
}

static int ff_erase(input_dev*dev,unsigned effect_id){
	(void)dev;(void)effect_id;
	ff_erases++;
	return ff_erase_error;
}

static int ff_playback(input_dev*dev,unsigned effect_id,int value){
	(void)dev;
	ff_last_id=(int)effect_id;
	ff_last_value=value;
	ff_plays++;
	return ff_play_error;
}

static int upload_rumble(ipcbus_kconn*conn,const char*path,int64_t strong,
	int64_t weak,int64_t replay_length,int64_t delay,bool include_delay,
	int64_t*id){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,FF_RUMBLE);
	ipcbus_write_key(&w,"direction");ipcbus_write_int(&w,0x4000);
	ipcbus_write_key(&w,"replay");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"length_ms");ipcbus_write_int(&w,replay_length);
	if(include_delay){
		ipcbus_write_key(&w,"delay_ms");ipcbus_write_int(&w,delay);
	}
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"parameters");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"strong");ipcbus_write_int(&w,strong);
	ipcbus_write_key(&w,"weak");ipcbus_write_int(&w,weak);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"UploadEffect",data,length,&length)))return r;
	return ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,
		NULL),"id"),id)?0:EBADMSG;
}

static int upload_container(ipcbus_kconn*conn,const char*path,unsigned kind){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	if(!kind)ipcbus_write_int(&w,0);
	else{
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"type");ipcbus_write_int(&w,FF_RUMBLE);
		ipcbus_write_key(&w,"direction");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"replay");
		if(kind==1){ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);}
		else ipcbus_write_int(&w,0);
		if(kind!=2){
			ipcbus_write_key(&w,"parameters");
			if(kind==3)ipcbus_write_int(&w,0);
			else{ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);}
		}
		ipcbus_write_map_end(&w);
	}
	if((r=finish(&w,&data,&length)))return r;
	return call(conn,path,"UploadEffect",data,length,&length);
}

static int inject_ff(ipcbus_kconn*conn,const char*path,int64_t code,
	int64_t value){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"events");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,EV_FF);
	ipcbus_write_key(&w,"code");ipcbus_write_int(&w,code);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Inject",data,length,&length);
	return r;
}

static int play_effect(ipcbus_kconn*conn,const char*path,int64_t id,
	int64_t count){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,id);
	ipcbus_write_key(&w,"count");ipcbus_write_int(&w,count);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"PlayEffect",data,length,&length);
	return r;
}

static int erase_effect(ipcbus_kconn*conn,const char*path,int64_t id){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,id);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"EraseEffect",data,length,&length);
	return r;
}

static int revoke_session(ipcbus_kconn*conn,const char*path){
	return empty_call(conn,path,"Revoke");
}

static int bad_condition(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,FF_SPRING);
	ipcbus_write_key(&w,"direction");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"parameters");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"axes");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"UploadEffect",data,length,&length);
	return r;
}

static int unsupported_effect(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_int(&w,FF_GAIN);
	ipcbus_write_key(&w,"direction");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"parameters");ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"UploadEffect",data,length,&length);
	return r;
}

static void kiosk_input_behavior_test(ipcbus_kconn*owner,input_dev*dev,
	const char*path){
	ipcbus_kconn*prefix=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value;
	input_event_row event;
	int r;
	if(cmdline_lookup("kiosk_guard_behavior_test")<0)return;
	check(!get(path,"Keys",&value),
		"kiosk input Keys is readable before the guard transition");
	prefix=owner;
	check(!ipcbus_kconn_subscribe_ex(prefix,"/kernel/input",NULL,
		IPCBUS_REG_PREFIX,1,&subscription),
		"subscribe to every input Events channel through the production prefix path");
	drain(prefix);
	input_report_key(dev,KEY_A,true);
	input_sync(dev);
	check(!recv_event(prefix,&event),
		"prefix observer receives the input event before transition");
	drain(prefix);
	check(!kiosk_guard_boot_unavailable(),
		"production kiosk transition enters the locked input profile");
	r=ipcbus_kproperty_get(path,"Keys",property_value,
		sizeof(property_value),&reply_len,NULL);
	check(r==EPERM,
		"an already published input Keys property is denied after transition");
	check(no_input_event(prefix),
		"transition clears prefix input queues and leaves no stale raw event");
	if(subscription)ipcbus_ksub_destroy(subscription);
}

static void input_ff_rate_refill(void){
	task_msleep(500);
}

static __attribute__((noinline)) void input_authorization_tests(
	const char*path,input_dev*dev){
	static const gid_t haptics_groups[]={AUX_HAPTICS_GID};
	static const gid_t control_groups[]={AUX_INPUT_GID};
	input_test_user*haptics=NULL,*control=NULL,*outside=NULL,*other=NULL;
	char haptics_sessions[INPUT_TEST_FF_SESSION_LIMIT][64]={{0}};
	char control_session[64]={0},outside_session[64]={0},other_session[64]={0};
	int64_t haptics_effect=-1;
	int64_t fractional_effect=-1;
	ipcbus_view value={0},properties={0},methods={0},channels={0},writable={0};
	unsigned uploads,plays,erases,mode,fractional_accepts=0;
	bool fractional_calls_ok=true;
	int r;
	haptics=test_user_create(1000,1000,haptics_groups,
		ARRAY_SIZE(haptics_groups));
	control=test_user_create(1001,1001,control_groups,
		ARRAY_SIZE(control_groups));
	outside=test_user_create(1002,1002,NULL,0);
	other=test_user_create(1003,1003,haptics_groups,
		ARRAY_SIZE(haptics_groups));
	check(haptics&&control&&outside&&other,
		"create input authorization test callers");
	if(outside)check(open_session(outside->conn,path,outside_session,
		sizeof(outside_session))==EACCES,
		"a caller outside input groups cannot open a session");
	r=input_handler_pressure_fill();
	check(!r,
		"fill the input handler table for FF-only session creation");
	if(haptics&&check(open_session(haptics->conn,path,haptics_sessions[0],
		sizeof(haptics_sessions[0]))==0,
		"a haptics caller opens an FF-only session without an input handler")){
		bool capabilities_ok=!get(haptics_sessions[0],"Capabilities",&value);
		properties=ipcbus_view_get(value,"properties");
		methods=ipcbus_view_get(value,"methods");
		channels=ipcbus_view_get(value,"channels");
		writable=ipcbus_view_get(value,"writable");
		check(capabilities_ok&&
			ipcbus_view_count(properties)==2&&
			string_array_has(properties,"OwnerBus")&&
			string_array_has(properties,"Capabilities")&&
			ipcbus_view_count(methods)==3&&
			string_array_has(methods,"UploadEffect")&&
			string_array_has(methods,"PlayEffect")&&
			string_array_has(methods,"EraseEffect")&&
			ipcbus_view_count(channels)==0&&
			ipcbus_view_count(writable)==0,
			"FF-only Capabilities expose only force-feedback methods and properties");
		check(list_mode(haptics_sessions[0],"Events",IPCBUS_KIND_CHANNEL,
			&mode)==ENOENT,
			"an FF-only session creates no Events channel");
		for(unsigned i=1;i<INPUT_TEST_FF_SESSION_LIMIT;i++)
			check(open_session(haptics->conn,path,haptics_sessions[i],
				sizeof(haptics_sessions[i]))==0,
				"a haptics owner may open up to four FF-only sessions");
		{
			char extra[64]={0};
			check(open_session(haptics->conn,path,extra,sizeof(extra))==EBUSY,
				"a haptics owner cannot exceed four FF-only sessions");
		}
		check(other&&open_session(other->conn,path,other_session,
			sizeof(other_session))==0,
			"a second owner bus has an independent FF-only session cap");
		ipcbus_kconn_destroy(haptics->conn);
		haptics->conn=NULL;
		check(!ipcbus_kconn_create(0,&haptics->conn),
			"recreate the first owner bus after closing its sessions");
		check(open_session(haptics->conn,path,haptics_sessions[0],
			sizeof(haptics_sessions[0]))==0,
			"closing an FF-only session frees its per-bus slot");
		uploads=ff_uploads;plays=ff_plays;erases=ff_erases;
		check(upload_rumble(haptics->conn,haptics_sessions[0],1000,500,120,0,
			true,&haptics_effect)==0&&haptics_effect>=0&&
			haptics_effect<(int64_t)dev->ff->max_effects&&
			ff_uploads==uploads+1,
			"a haptics session uploads a force-feedback effect");
		if(haptics_effect>=0)check(play_effect(haptics->conn,
			haptics_sessions[0],haptics_effect,1)==0&&ff_plays==plays+1,
			"a force-feedback-only session can play an effect");
		check(play_effect(haptics->conn,haptics_sessions[0],haptics_effect,1)==0&&
			play_effect(haptics->conn,haptics_sessions[0],haptics_effect,1)==0&&
			play_effect(haptics->conn,haptics_sessions[0],haptics_effect,1)==EAGAIN,
			"force-feedback playback uses a per-session token bucket");
		{
			unsigned stop_plays=ff_plays;
			check(play_effect(haptics->conn,haptics_sessions[0],haptics_effect,0)==0&&
				ff_plays==stop_plays+1U&&ff_last_value==0,
				"count=0 stops an effect after the token burst is exhausted");
		}
		check(open_session(haptics->conn,path,haptics_sessions[1],
			sizeof(haptics_sessions[1]))==0,
			"a fresh FF session starts with an independent rate bucket");
		check(upload_rumble(haptics->conn,haptics_sessions[1],1000,500,120,0,
			true,&fractional_effect)==0&&
			play_effect(haptics->conn,haptics_sessions[1],fractional_effect,1)==0&&
			play_effect(haptics->conn,haptics_sessions[1],fractional_effect,1)==0&&
			play_effect(haptics->conn,haptics_sessions[1],fractional_effect,1)==0&&
			play_effect(haptics->conn,haptics_sessions[1],fractional_effect,1)==EAGAIN,
			"a fresh FF bucket exhausts its upload and playback burst");
		for(unsigned attempt=0;attempt<10U;attempt++){
			int result;
			task_msleep(20);
			result=play_effect(haptics->conn,haptics_sessions[1],
				fractional_effect,1);
			if(!result)fractional_accepts++;
			else if(result!=EAGAIN)fractional_calls_ok=false;
		}
		check(fractional_calls_ok&&fractional_accepts>=1U,
			"force-feedback rate limiting carries fractional credit across short gaps");
		if(fractional_effect>=0)check(!erase_effect(haptics->conn,
			haptics_sessions[1],fractional_effect),
			"erase the fractional-credit test effect");
		erases=ff_erases;
		check(grab(haptics->conn,haptics_sessions[0],true)==EACCES,
			"a force-feedback-only session rejects Grab");
		check(inject(haptics->conn,haptics_sessions[0],EV_KEY,KEY_A,1)==EACCES,
			"a force-feedback-only session rejects Inject");
		check(set_keycode(haptics->conn,haptics_sessions[0],0,0x1e,false,true,
			KEY_1)==EACCES,
			"a force-feedback-only session rejects SetKeycode");
		check(set_axis(haptics->conn,haptics_sessions[0],ABS_Y,100,0,200)==EACCES,
			"a force-feedback-only session rejects SetAxis");
		check(set_repeat(haptics->conn,haptics_sessions[0],300,40)==EACCES,
			"a force-feedback-only session rejects SetRepeat");
		check(resync(haptics->conn,haptics_sessions[0])==EACCES,
			"a force-feedback-only session rejects Resync");
		check(revoke_session(haptics->conn,haptics_sessions[0])==EACCES,
			"a force-feedback-only session rejects Revoke");
		check(get(haptics_sessions[0],"State",&value)==EACCES,
			"a force-feedback-only session rejects State reads");
		check(get(haptics_sessions[0],"Configuration",&value)==EACCES,
			"a force-feedback-only session rejects Configuration reads");
		check(configuration(haptics_sessions[0],"monotonic",0,0,false)==EACCES,
			"a force-feedback-only session rejects Configuration writes");
		if(haptics_effect>=0)check(erase_effect(haptics->conn,
			haptics_sessions[0],haptics_effect)==0&&ff_erases==erases+1,
			"a force-feedback-only session erases its effect");
		{
			int64_t flush_effect=-1;
			unsigned flush_erases=ff_erases;
			input_ff_rate_refill();
			check(upload_rumble(haptics->conn,haptics_sessions[1],1000,500,
				120,0,true,&flush_effect)==0&&
				play_effect(haptics->conn,haptics_sessions[1],flush_effect,1)==0,
				"an FF-only session owns an effect before bus destruction");
			ipcbus_kconn_destroy(haptics->conn);
			haptics->conn=NULL;
			check(ff_erases==flush_erases+1,
				"bus destruction flushes the FF-only session's effect");
		}
	}
	input_handler_pressure_clear();
	if(control&&check(open_session(control->conn,path,control_session,
		sizeof(control_session))==0,
		"an input-control caller opens a full session")){
		check(inject(control->conn,control_session,EV_KEY,KEY_1,1)==0&&
			inject(control->conn,control_session,EV_SYN,SYN_REPORT,0)==0&&
			resync(control->conn,control_session)==0,
			"input-control sessions retain Inject and Resync on a real device");
		check(grab(control->conn,control_session,true)==EPERM&&
			set_keycode(control->conn,control_session,0,0x1e,false,true,
			KEY_A)==EPERM&&
			set_axis(control->conn,control_session,ABS_Y,100,0,200)==EPERM&&
			set_repeat(control->conn,control_session,300,40)==EPERM,
			"input-control sessions cannot reconfigure a real device");
	}
	test_users_destroy();
}

static void input_tests(void){
	ipcbus_kconn*conn=NULL,*second_conn=NULL,*third_conn=NULL;
	ipcbus_kconn*early_conn=NULL;
	ipcbus_ksub*subscription=NULL;
	input_dev*dev=zalloc(sizeof(*dev));
	input_event_row event;
	ipcbus_view value,rows;
	char path[64]={0},session[64]={0},second[64]={0},third[64]={0};
	int64_t number,effect_id=-1;
	unsigned mode;
	int r;
	if(!dev){check(false,"allocate synthetic input device");return;}
	dev->name="ipcbus-input-test";
	dev->phys="ipcbus-input-test/0";
	dev->kind=INPUT_DEVICE_KEYBOARD;
	dev->id=(input_id){.bustype=BUS_VIRTUAL,.vendor=0x1209,.product=1};
	if(input_set_capability(dev,EV_KEY,KEY_A)||
	   input_set_capability(dev,EV_KEY,KEY_1)||
	   input_set_capability(dev,EV_KEY,KEY_ESC)||
	   input_set_abs_params(dev,ABS_X,0,1000,1,2,3)||
	   input_set_abs_params(dev,ABS_Y,0,500,0,0,1)||
	   input_set_capability(dev,EV_FF,FF_RUMBLE)||
	   input_set_capability(dev,EV_FF,FF_CONSTANT)){
		check(false,"configure synthetic input capabilities");
		goto out;
	}
	if(input_ff_create(dev,4)){
		check(false,"create synthetic force feedback");
		goto out;
	}
	dev->ff->upload=ff_upload;
	dev->ff->erase=ff_erase;
	dev->ff->playback=ff_playback;
	if(!check(!input_register_device(dev),"register the synthetic input device"))
		goto out;
	if((r=find_object(dev,path,sizeof(path)))){
		log_error("input object lookup: %d",r);
		check(false,"publish the synthetic input object");
		goto out;
	}
	check(!lookup_method("/kernel/input","ListPage",0,NS_CAP_FULL)&&
		!lookup_method("/kernel/input","ListPage",0,0)&&
		!lookup_method("/kernel/input","ListPage",1000,0),
		"input collection ListPage lookup is available to public callers");
	check(!list_mode(path,"Snapshot",IPCBUS_OBJ_METHOD,&mode)&&mode==0500,
		"Snapshot is restricted to the device owner");
	check(!lookup_method(path,"Snapshot",0,NS_CAP_FULL)&&
		!lookup_method(path,"Snapshot",0,0)&&
		lookup_method(path,"Snapshot",1000,0)==EACCES,
		"uid 1000 cannot look up Snapshot Axes");
	check(!get(path,"Device",&value)&&
		!strcmp(ipcbus_view_string(value,NULL),path),
		"input Device names its canonical object");
	check(!get(path,"Instance",&value)&&ipcbus_view_int(value,&number)&&
		number>0,"input Instance is a positive boot-local allocation");
	check(!get(path,"Generation",&value)&&ipcbus_view_int(value,&number)&&
		number>0,"input Generation starts positive");
	check(!get(path,"Capabilities",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"schema_version"),&number)&&
		number==1&&ipcbus_view_get(value,"methods").at,
		"input Capabilities advertises the schema and methods");
	if(!check(!get(path,"Info",&value),"read synthetic input Info"))goto out;
	check(!strcmp(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL),
		dev->name)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"phys"),NULL),
		dev->phys)&&ipcbus_view_int(ipcbus_view_get(value,"bus"),&number)&&
		number==BUS_VIRTUAL,"input Info reports name, phys and bus");
	if(!check(!snapshot(NULL,path,"SupportedEvents",&rows),
	   "snapshot supported input events"))goto out;
	check(ipcbus_view_count(rows)==5&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,0),"type"),
		&number)&&number==EV_SYN&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,1),"type"),
		&number)&&number==EV_KEY&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,2),"type"),
		&number)&&number==EV_ABS,
		"SupportedEvents includes complete event groups");
	if(!check(!snapshot(NULL,path,"Axes",&rows),"snapshot input axes"))goto out;
	check(ipcbus_view_count(rows)==2&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,0),"code"),
		&number)&&number==ABS_X&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(rows,0),"max"),
		&number)&&number==1000,"Axes reports absolute axis geometry");
	check(!get(path,"Effects",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"maximum"),&number)&&number==4&&
		array_has(ipcbus_view_get(value,"supported"),FF_RUMBLE),
		"Effects advertises slots and supported effects");
	check(!list_mode(path,"Info",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0444,
		"input Info is public metadata");
	check(!list_mode(path,"Keys",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0400,
		"raw key state is restricted");
	check(!list_mode(path,"Changed",IPCBUS_OBJ_CHANNEL,&mode)&&mode==0400,
		"input change events are restricted");
	check(!list_mode(path, "Open", IPCBUS_OBJ_METHOD, &mode) && mode == 0610,
	      "opening an input session requires Input authority");
	check(acl_denies_outside_uid(path),
		"an input session ACL admits its named uid and refuses others");
	if(!check(!ipcbus_kconn_create(0,&conn),"create input test bus"))goto out;
	if(!check(!open_session(conn,path,session,sizeof(session)),
	   "open an input session"))goto out;
	{
		char early_session[64]={0};
		bool opened_early=check(!ipcbus_kconn_create(0,&early_conn),
			"create the immediate-close bus");
		if(opened_early)opened_early=check(!open_session(early_conn,path,
			early_session,sizeof(early_session)),
			"publish a session before immediate bus close");
		if(early_conn){
			ipcbus_kconn_destroy(early_conn);
			early_conn=NULL;
		}
		task_msleep(10);
		check(opened_early&&ipcbus_kproperty_get(early_session,"State",
			reply,sizeof(reply),&reply_len,NULL)==ENOENT,
			"immediate bus close destroys only the fully published session");
	}
	check(!list_mode(session,"State",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0400,
		"session State is private");
	check(!list_mode(session,"Events",IPCBUS_OBJ_CHANNEL,&mode)&&mode==0400,
		"session Events are private");
	check(!get(session,"Configuration",&value)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"clock"),NULL),
		"monotonic")&&ipcbus_view_count(ipcbus_view_get(value,"event_masks"))==0,
		"Configuration defaults to monotonic and no masks");
	check(!get(session,"OwnerBus",&value)&&ipcbus_view_int(value,&number)&&
		number>0,"a kernel session records its owning bus");
	if(!check(!ipcbus_kconn_subscribe(conn,session,"Events",1,&subscription),
	   "subscribe to session input events"))goto out;
	drain(conn);
	input_report_key(dev,KEY_A,true);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_KEY&&
		event.code==KEY_A&&event.value==1&&!event.clocked&&
		event.timestamp_ns>0&&!event.synthetic,
		"deliver a physical key press with a monotonic timestamp");
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"preserve the SYN_REPORT frame boundary");
	input_report_abs(dev,ABS_X,321);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_ABS&&
		event.code==ABS_X&&event.value==321,"deliver an absolute axis frame");
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"finish the axis frame");
	check(!configuration(session,"realtime",EV_KEY,KEY_A,true),
		"configure a realtime clock and key-only mask");
	input_report_key(dev,KEY_1,true);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"masking drops an unselected key but keeps the frame");
	input_report_key(dev,KEY_A,true);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_KEY&&
		event.code==KEY_A&&event.clocked&&event.timestamp_ns>0,
		"selected events carry the configured realtime clock");
	check(!recv_event(conn,&event)&&event.type==EV_SYN,
		"realtime frames retain SYN_REPORT");
	check(!configuration(session,"monotonic",0,0,false),
		"restore the monotonic unfiltered clock");
	check(!resync(conn,session),"resynchronize selected session types");
	rows=ipcbus_view_root(reply,reply_len,NULL);
	value=ipcbus_view_get(rows,"state");
	check(ipcbus_view_get(value,"keys").at&&ipcbus_view_int(
		ipcbus_view_get(rows,"sequence"),&number)&&number>=0,
		"Resync returns the selected current state and sequence");
	/* A real device is never the injector's to take: Inject is all it is given. */
	check(grab(conn,session,true)==EPERM&&!dev->grab&&
		grab(conn,session,false)==EPERM,
		"a session cannot grab a real keyboard from its readers");
	if(!check(!ipcbus_kconn_create(0,&second_conn),"create a second input bus"))
		goto out;
	if(!check(!open_session(second_conn,path,second,sizeof(second)),
	   "open a second input session"))goto out;
	check(grab(second_conn,second,true)==EPERM&&!dev->grab,
		"nor can a second session");
	input_report_key(dev,KEY_ESC,true);
	input_sync(dev);
	check(!recv_event(conn,&event)&&event.type==EV_KEY&&event.code==KEY_ESC,
		"the real keyboard's events still reach its reader");
	drain(conn);drain(second_conn);
	check(!inject(second_conn,second,EV_KEY,KEY_1,1)&&
		!inject(second_conn,second,EV_SYN,SYN_REPORT,0),
		"an authorized session injects a complete frame");
	check(!recv_event(conn,&event)&&event.type==EV_KEY&&
		event.code==KEY_1&&event.value==1&&event.synthetic,
		"injected keys reach other readers marked synthetic");
	check(!recv_event(conn,&event)&&event.type==EV_SYN&&
		event.code==SYN_REPORT,"injection preserves its frame boundary");
	/* Nor are its keymap, axes and repeat: a request is refused before it is read. */
	{
		unsigned delay=dev->rep[REP_DELAY],period=dev->rep[REP_PERIOD];
		int axis_max=dev->absinfo[ABS_Y].maximum;
		check(set_keycode(conn,session,0,0,false,false,KEY_A)==EPERM&&
			set_keycode(conn,session,0,0x1e,true,true,KEY_A)==EPERM&&
			set_keycode(conn,session,0,0x1e,false,true,KEY_1)==EPERM,
			"a real keyboard's keymap is not the injector's to change");
		check(set_axis(conn,session,ABS_Y,100,20,10)==EPERM&&
			set_axis(conn,session,ABS_Y,100,0,200)==EPERM&&
			dev->absinfo[ABS_Y].maximum==axis_max,
			"a real device's axes are not the injector's to change");
		check(set_repeat(conn,session,300,40)==EPERM&&
			dev->rep[REP_DELAY]==delay&&dev->rep[REP_PERIOD]==period,
			"a real keyboard's repeat timing is not the injector's to change");
	}
	check(upload_rumble(conn,session,1000,500,180,0,false,&effect_id)==EINVAL,
		"a rumble replay requires both length and delay");
	{
		unsigned uploads=ff_uploads;
		check(upload_container(conn,session,0)==EINVAL&&
			upload_container(conn,session,1)==EINVAL&&
			upload_container(conn,session,2)==EINVAL&&
			upload_container(conn,session,3)==EINVAL&&ff_uploads==uploads,
			"UploadEffect rejects non-map request, replay and parameters containers");
		check(upload_rumble(conn,session,-1,0,100,0,true,&number)==EINVAL&&
			upload_rumble(conn,session,65536,0,100,0,true,&number)==EINVAL&&
			upload_rumble(conn,session,0,-1,100,0,true,&number)==EINVAL&&
			upload_rumble(conn,session,0,65536,100,0,true,&number)==EINVAL&&
			upload_rumble(conn,session,0,0,-1,0,true,&number)==EINVAL&&
			upload_rumble(conn,session,0,0,65536,0,true,&number)==EINVAL&&
			upload_rumble(conn,session,0,0,100,-1,true,&number)==EINVAL&&
			upload_rumble(conn,session,0,0,100,65536,true,&number)==EINVAL&&
			ff_uploads==uploads,
			"UploadEffect rejects magnitude, length and delay overflow or negatives");
	}
	{
		bool uploaded=check(!upload_rumble(
			conn,session,1000,500,180,0,true,&effect_id
		)&&effect_id>=0&&effect_id<(int64_t)dev->ff->max_effects&&
			ff_uploads==1&&ff_last_type==FF_RUMBLE&&
			ff_last_length==180&&ff_last_delay==0&&ff_last_strong==1000&&
			ff_last_weak==500,
			"upload a bounded rumble effect with a valid effect id");
		check(bad_condition(conn,session)==EINVAL,
			"conditions require exactly two axes");
		check(unsupported_effect(conn,session)==EOPNOTSUPP,
			"an unsupported effect type is refused explicitly");
		if(uploaded){
			check(upload_rumble(
				second_conn,session,1000,500,180,0,true,&number
			)==EACCES,"another bus cannot call session methods");
			check(play_effect(second_conn,second,effect_id,1)==EACCES,
				"only the effect owner may play it");
			check(!play_effect(conn,session,effect_id,2)&&ff_plays==1&&
				ff_last_id==effect_id&&ff_last_value==2,
				"the owner plays its uploaded effect");
			ff_play_error=ENODEV;
			check(play_effect(conn,session,effect_id,1)==ENODEV&&ff_plays==2,
				"a driver's synchronous playback error reaches PlayEffect");
			ff_play_error=EIO;
			check(play_effect(conn,session,effect_id,1)==EIO&&ff_plays==3,
				"a driver's I/O playback error reaches PlayEffect");
			ff_play_error=0;
			check(erase_effect(second_conn,second,effect_id)==EACCES,
				"only the effect owner may erase it");
			check(!erase_effect(conn,session,effect_id)&&ff_erases==1,
				"the owner erases its uploaded effect");
			effect_id=-1;
		}
		{
			int64_t endpoint=-1;
			input_ff_rate_refill();
			bool uploaded=check(!upload_rumble(
				conn,session,0,UINT16_MAX,0,UINT16_MAX,true,&endpoint
			)&&endpoint>=0&&endpoint<(int64_t)dev->ff->max_effects&&
				ff_last_length==0&&ff_last_delay==UINT16_MAX&&
				ff_last_strong==0&&ff_last_weak==UINT16_MAX,
				"UploadEffect accepts legal magnitude and timing endpoints");
			if(uploaded){
				unsigned plays=ff_plays,erases=ff_erases;
				check(play_effect(second_conn,second,endpoint,1)==EACCES&&
					inject_ff(second_conn,second,endpoint,1)==EINVAL&&
					ff_plays==plays,
					"another effect owner cannot play or inject this effect");
				check(inject_ff(conn,session,endpoint,1)==EINVAL&&
					ff_plays==plays,
					"keyboard sessions reject raw FF Inject even for the effect owner");
				check(!erase_effect(conn,session,endpoint)&&ff_erases==erases+1,
					"the endpoint effect is erased after the inject checks");
			}
		}
	}
	{
		int64_t failed_id=-1;
		input_ff_rate_refill();
		ff_upload_error=EIO;
		check(upload_rumble(conn,session,800,400,100,0,true,&failed_id)==EIO&&
			failed_id==-1,
			"a failed Upload leaves no effect id for cleanup");
		ff_upload_error=0;
	}
	{
		int64_t cleanup_id=-1;
		unsigned plays_before,erases_before;
		input_ff_rate_refill();
		bool uploaded=check(!upload_rumble(
			conn,session,800,400,100,0,true,&cleanup_id
		),"upload an effect for erase-error cleanup");
		ff_play_error=ENODEV;
		ff_erase_error=EIO;
		plays_before=ff_plays;
		erases_before=ff_erases;
		if(uploaded&&check(cleanup_id>=0&&
		   cleanup_id<(int64_t)dev->ff->max_effects,
		   "the erase-cleanup upload has a valid effect id")){
			check(erase_effect(conn,session,cleanup_id)==EIO&&
				ff_plays==plays_before+1&&ff_last_value==0&&
				ff_erases==erases_before+1,
				"erase stops and erases despite callback errors");
			check(play_effect(conn,session,cleanup_id,1)==EINVAL,
				"erase releases the owner/effect after callback errors");
		}
	}
	{
		int64_t flush_id=-1;
		unsigned plays_before,erases_before;
		input_ff_rate_refill();
		bool uploaded=check(!upload_rumble(
			conn,session,700,300,90,0,true,&flush_id
		),"upload an effect for flush-error cleanup");
		ff_play_error=ENODEV;
		ff_erase_error=EIO;
		plays_before=ff_plays;
		erases_before=ff_erases;
		input_ff_flush(dev,NULL);
		if(uploaded&&check(flush_id>=0&&
		   flush_id<(int64_t)dev->ff->max_effects,
		   "the flush-cleanup upload has a valid effect id"))
			check(ff_plays==plays_before+1&&ff_last_value==0&&
				ff_erases==erases_before+1&&
				dev->ff->owners[flush_id]==NULL&&
				dev->ff->effects[flush_id].type==0,
				"flush stops and erases despite errors and releases the effect");
	}
	{
		int64_t session_id=-1;
		bool opened=false,flushed=false;
		ff_play_error=ENODEV;
		ff_erase_error=EIO;
		if(check(!ipcbus_kconn_create(0,&third_conn),
		   "create a third input bus")){
			opened=check(!open_session(
				third_conn,path,third,sizeof(third)
			),"open a third input session");
			if(opened)opened=check(!upload_rumble(
				third_conn,third,600,200,80,0,true,&session_id
			),"upload an effect for session cleanup");
		}
		if(third_conn){
			ipcbus_kconn_destroy(third_conn);
			third_conn=NULL;
		}
		if(session_id>=0&&session_id<(int64_t)dev->ff->max_effects)
			for(unsigned wait=0;wait<100U;wait++){
				bool done=false;
				if(mutex_lock(&dev->ff->lock)==0){
					done=!dev->ff->owners[session_id]&&
						dev->ff->effects[session_id].type==0;
					mutex_unlock(&dev->ff->lock);
				}
				if(done){flushed=true;break;}
				task_msleep(10);
			}
		check(opened&&session_id>=0&&
			session_id<(int64_t)dev->ff->max_effects&&flushed,
			"session destruction flushes the effect despite callback errors");
	}
	{
		int64_t revoke_id=-1;
		unsigned plays_before,erases_before;
		ff_play_error=0;
		ff_erase_error=0;
		bool uploaded=check(!upload_rumble(second_conn,second,900,100,80,0,
			true,&revoke_id),"upload an effect for synchronous revoke");
		if(uploaded){
			int revoke_result;
			check(!play_effect(second_conn,second,revoke_id,1),
				"start the effect before synchronous revoke");
			plays_before=ff_plays;
			erases_before=ff_erases;
			revoke_result=revoke_session(second_conn,second);
			check(!revoke_result&&
				ff_plays==plays_before+1&&ff_last_value==0&&
				ff_erases==erases_before+1&&dev->ff->owners[revoke_id]==NULL,
				"revoke synchronously stops playback and releases its slot");
		}
	}
	ff_play_error=0;
	ff_erase_error=0;
	input_authorization_tests(path,dev);
	kiosk_input_behavior_test(conn,dev,path);
	kiosk_channel_revoke_behavior_test();
	check(!input_unregister_device(dev),"remove synthetic input device");
	check(ipcbus_kproperty_get(path,"Info",reply,sizeof(reply),&reply_len,
		NULL)==ENOENT,"removal withdraws the input object");
	r=empty_call(conn,session,"Resync");
	check(r==ENOENT||r==ESTALE,"removal closes the input session");
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(third_conn)ipcbus_kconn_destroy(third_conn);
	if(early_conn)ipcbus_kconn_destroy(early_conn);
	if(second_conn)ipcbus_kconn_destroy(second_conn);
	if(conn)ipcbus_kconn_destroy(conn);
	if(dev){
		if(dev->registered)(void)input_unregister_device(dev);
		free(dev);
	}
}

static bool inject_current(void){
	ipcbus_kcall fake={0};
	ipcbus_sender_current(&fake.who,NULL);
	fake.who.pid=fake.who.pid?:7;
	return input_inject_authorized(&fake);
}

/* The calling test task takes on group ids on top of the credentials it entered. */
typedef struct inject_groups_saved{
	gid_t egid;
	uint32_t ngroups;
	gid_t groups[TASK_NGROUPS];
}inject_groups_saved;

static void inject_groups_enter(inject_groups_saved*saved,gid_t egid,
	const gid_t*groups,uint32_t ngroups){
	task*t=task_current();
	saved->egid=t->egid;
	saved->ngroups=t->ngroups;
	memcpy(saved->groups,t->groups,sizeof(saved->groups));
	t->egid=egid;
	t->ngroups=ngroups;
	if(ngroups)memcpy(t->groups,groups,ngroups*sizeof(*groups));
}

static void inject_groups_leave(const inject_groups_saved*saved){
	task*t=task_current();
	t->egid=saved->egid;
	t->ngroups=saved->ngroups;
	memcpy(t->groups,saved->groups,sizeof(t->groups));
}

static void inject_authority_tests(void){
	static const bool allowed[ROLE_CREDS_KINDS]={true,false,false,false,false,false,false};
	static const char*const text[ROLE_CREDS_KINDS]={
		"admin root with CAP_SYS_ADMIN may inject",
		"root without the admin role may not inject",
		"admin with a non-root real uid may not inject",
		"admin with a non-root effective uid may not inject",
		"an ordinary shell may not inject",
		"another system service may not inject",
		"admin without CAP_SYS_ADMIN may not inject"};
	role_creds_saved saved;
	inject_groups_saved groups;
	for(unsigned kind=0;kind<ROLE_CREDS_KINDS;kind++){
		role_creds_enter_kind(&saved,kind,NS_CAP_SYS_ADMIN);
		check(inject_current()==allowed[kind],text[kind]);
		role_creds_leave(&saved);
	}
	role_creds_enter(&saved,AUX_ROLE_SERVICE,"emulated-input",0,0,0);
	check(inject_current(),"emulated-input keeps injecting");
	role_creds_leave(&saved);
	role_creds_enter(&saved,AUX_ROLE_SERVICE,"apphost-input-test",0,0,0);
	check(inject_current(),"apphost-input-test keeps injecting");
	role_creds_leave(&saved);
	/* An unprivileged shell has no other way in, so only its groups decide. */
	role_creds_enter_kind(&saved,ROLE_CREDS_SHELL,NS_CAP_SYS_ADMIN);
	inject_groups_enter(&groups,AUX_INPUT_GID,NULL,0);
	check(inject_current(),"a caller whose effective gid is the input group may inject");
	inject_groups_leave(&groups);
	inject_groups_enter(&groups,2000,(const gid_t[]){2001,AUX_INPUT_GID},2);
	check(inject_current(),"a caller with the input group among its supplementary groups may inject");
	inject_groups_leave(&groups);
	inject_groups_enter(&groups,AUX_INPUT_GID+1,(const gid_t[]){AUX_INPUT_GID-1,2001},2);
	check(!inject_current(),"a caller outside the input group may not inject");
	inject_groups_leave(&groups);
	role_creds_leave(&saved);
}

static bool test_bit_key(const input_dev*dev,unsigned code){
	return !!(dev->keystate[code/64U]&BIT(code%64U));
}

#define TOUCH_W 1080
#define TOUCH_H 2400
#define MT_VALUE(dev,slot,code) ((dev)->mt_values[slot][(code)-INPUT_MT_VALUE_MIN])

static bool next_event_is(ipcbus_kconn*conn,int type,int code,int value,
	bool synthetic){
	input_event_row event;
	return !recv_event(conn,&event)&&event.type==type&&event.code==code&&
		event.value==value&&event.synthetic==synthetic;
}

/* A stand-in for the window manager: a handler fed by the core's dispatch. */
struct touch_tap{
	input_dev*dev;
	unsigned count;
	input_event_data events[16];
};

static bool touch_tap_match(input_dev*dev,void*data){
	struct touch_tap*tap=data;
	return dev==tap->dev;
}

static void touch_tap_event(input_dev*dev,const input_event_data*event,void*data){
	struct touch_tap*tap=data;
	(void)dev;
	if(tap->count<ARRAY_SIZE(tap->events))tap->events[tap->count++]=*event;
}

#define VIRTUAL_NAME "emulated-input virtual touchscreen"
#define INPUT_DESTROY_WAIT_MS 1000U

/* Session and device teardown is queued, so a fixed sleep cannot prove it ran. */
static bool input_wait_destroyed(const char *session, const char *device)
{
	uint64_t deadline = timer_read_milliseconds() + INPUT_DESTROY_WAIT_MS;

	for (;;) {
		size_t needed = 0;
		int session_state = session ? ipcbus_kproperty_get(session, "State",
			NULL, 0, &needed, NULL) : ENOENT;
		int device_info = device ? ipcbus_kproperty_get(device, "Info",
			NULL, 0, &needed, NULL) : ENOENT;

		if (!input_find_device(VIRTUAL_NAME) &&
			(!session || session_state == ENOENT) &&
			(!device || device_info == ENOENT))
			return true;
		if (timer_read_milliseconds() >= deadline)
			return false;
		task_msleep(1);
	}
}

/* CreateVirtual on a touchscreen: the owner's session and the new device. */
static int create_virtual(ipcbus_kconn*conn,const char*path,char*session,
	size_t session_size,char*device,size_t device_size){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"CreateVirtual",data,length,&length)))return r;
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	const char*created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	const char*named=ipcbus_view_string(ipcbus_view_get(root,"device"),NULL);
	if(!created||!named||strlen(created)>=session_size||
	   strlen(named)>=device_size)return EBADMSG;
	strcpy(session,created);
	strcpy(device,named);
	return 0;
}

struct inject_race{
	ipcbus_kconn*conn;
	char path[64];
	uint8_t request[512];
	size_t length;
	uint64_t reply[256];
	completion start;
	int last;
	bool done;
};

/* Injects touch frames as fast as the limiter lets it, until it is refused. */
static int inject_race_main(void*argument){
	struct inject_race*race=argument;
	(void)wait_for_completion(&race->start);
	for(unsigned i=0;i<4000;i++){
		int32_t status=0;
		size_t length=0;
		int e,r=selftest_wait_call(race->conn,race->path,"Inject",race->request,
			race->length,race->reply,sizeof(race->reply),&length,&status,0);
		e=r?:status<0?-status:0;
		race->last=e;
		if(e==EAGAIN)task_msleep(1);
		else if(e)break;
	}
	race->done=true;
	return race->last;
}

static void touch_tests(void){
	ipcbus_kconn*owner_conn=NULL,*reader_conn=NULL,*other_conn=NULL;
	ipcbus_kconn*creator_conn=NULL;
	ipcbus_ksub*subscription=NULL;
	input_dev*source=zalloc(sizeof(*source)),*virtual=NULL;
	struct touch_tap tap={0};
	input_handler consumer={
		.match=touch_tap_match,.event_data=touch_tap_event,.data=&tap,
	};
	bool consumer_registered=false;
	char path[64]={0},owner[64]={0},device[64]={0},reader[64]={0};
	char source_session[64]={0};
	unsigned seen;
	int r;
	if(!source){check(false,"allocate synthetic touchscreen");return;}
	source->name="ipcbus-touch-test";
	source->phys="ipcbus-touch-test/0";
	source->kind=INPUT_DEVICE_TOUCHSCREEN;
	source->id=(input_id){.bustype=BUS_VIRTUAL,.vendor=0x1209,.product=2};
	if(input_set_capability(source,EV_KEY,BTN_TOUCH)||
	   input_set_abs_params(source,ABS_MT_POSITION_X,0,TOUCH_W-1,0,0,0)||
	   input_set_abs_params(source,ABS_MT_POSITION_Y,0,TOUCH_H-1,0,0,0)||
	   input_set_abs_params(source,ABS_MT_PRESSURE,0,255,0,0,0)||
	   input_set_abs_params(source,ABS_Z,0,10,0,0,0)||
	   input_mt_init_slots(source,2,INPUT_MT_DIRECT)){
		check(false,"configure synthetic touchscreen");
		goto out;
	}
	if(!check(!input_register_device(source),"register the synthetic touchscreen"))
		goto out;
	if((r=find_object(source,path,sizeof(path)))){
		check(false,"publish the synthetic touchscreen object");
		goto out;
	}
	check(!list_mode(path,"CreateVirtual",IPCBUS_OBJ_METHOD,&seen)&&
		seen==0600,"CreateVirtual is as restricted as Open");
	check(lookup_method(path,"CreateVirtual",1000,0)==EACCES&&
		lookup_method(path,"CreateVirtual",2000,0)==EACCES&&
		lookup_method(path,"Open",1000,0)==EACCES,
		"CreateVirtual and Open are refused to uid 1000 and the shell uid");
	if(!check(!ipcbus_kconn_create(0,&owner_conn)&&
	   !ipcbus_kconn_create(0,&reader_conn)&&!ipcbus_kconn_create(0,&other_conn),
	   "create touch test buses"))goto out;
	if(!check(!open_session(other_conn,path,source_session,sizeof(source_session)),
	   "open a session on the real touchscreen"))goto out;
	{
		const struct touch_event down[]={
			{EV_ABS,ABS_MT_SLOT,0},{EV_ABS,ABS_MT_TRACKING_ID,7},
			{EV_ABS,ABS_MT_POSITION_X,540},{EV_ABS,ABS_MT_POSITION_Y,1200},
			{EV_SYN,SYN_REPORT,0},
		};
		const struct touch_event touch_key[]={{EV_KEY,BTN_TOUCH,1}};
		const struct touch_event sync[]={{EV_SYN,SYN_REPORT,0}};
		check(inject_many(other_conn,source_session,down,5)==EPERM&&
			inject_many(other_conn,source_session,touch_key,1)==EPERM&&
			inject_many(other_conn,source_session,sync,1)==EPERM,
			"a real touchscreen takes no injected axes, BTN_TOUCH or SYN_REPORT");
		check(set_axis(other_conn,source_session,ABS_MT_TRACKING_ID,-1,-1,65535)==
			EPERM&&set_axis(other_conn,source_session,ABS_MT_POSITION_X,0,0,100)==
			EPERM,"SetAxis cannot touch a real touchscreen's multitouch axes");
		check(grab(other_conn,source_session,true)==EPERM&&!source->grab&&
			set_keycode(other_conn,source_session,0,0,true,false,KEY_A)==EPERM&&
			set_repeat(other_conn,source_session,300,50)==EPERM,
			"a real touchscreen can be neither grabbed nor have its keymap or repeat set");
	}
	if(!check(!create_virtual(owner_conn,path,owner,sizeof(owner),device,
	   sizeof(device)),"CreateVirtual makes a device and its session"))goto out;
	virtual=input_find_device(VIRTUAL_NAME);
	if(!check(virtual&&virtual!=source&&virtual->virtual_touch&&
	   virtual->kind==INPUT_DEVICE_TOUCHSCREEN,"the virtual touchscreen exists"))
		goto out;
	check(virtual->absinfo[ABS_MT_POSITION_X].maximum==TOUCH_W-1&&
		virtual->absinfo[ABS_MT_POSITION_X].minimum==0&&
		virtual->absinfo[ABS_MT_POSITION_Y].maximum==TOUCH_H-1&&
		virtual->absinfo[ABS_MT_PRESSURE].maximum==255&&
		virtual->mt_slot_count==2&&
		input_test_capability(virtual,EV_KEY,BTN_TOUCH)&&
		!input_test_capability(virtual,EV_ABS,ABS_Z)&&
		!input_test_capability(virtual,EV_ABS,ABS_X),
		"the virtual touchscreen has the real one's ranges and no more axes");
	tap.dev=virtual;
	consumer_registered=check(!input_register_handler(&consumer),
		"register a window-manager style handler on the virtual touchscreen");
	if(!check(!open_session(reader_conn,device,reader,sizeof(reader)),
	   "open a reader session on the virtual touchscreen")||
	   !check(!ipcbus_kconn_subscribe(reader_conn,reader,"Events",1,
	   &subscription),"subscribe to virtual touch events"))goto out;
	drain(reader_conn);
	/* A real finger is mid-frame on the real device while the injector acts. */
	input_mt_slot(source,0);
	input_mt_report_slot_state(source,MT_TOOL_FINGER,true);
	input_report_abs(source,ABS_MT_POSITION_X,5);
	input_report_abs(source,ABS_MT_POSITION_Y,6);
	{
		const struct touch_event down[]={
			{EV_ABS,ABS_MT_SLOT,0},{EV_ABS,ABS_MT_TRACKING_ID,7},
			{EV_ABS,ABS_MT_POSITION_X,540},{EV_ABS,ABS_MT_POSITION_Y,1200},
			{EV_ABS,ABS_MT_PRESSURE,100},{EV_KEY,BTN_TOUCH,1},
			{EV_SYN,SYN_REPORT,0},
		};
		bool accepted=check(!inject_many(owner_conn,owner,down,7),
			"a touch-down frame is accepted by the owner of a virtual touchscreen");
		check(accepted&&next_event_is(reader_conn,EV_ABS,ABS_MT_SLOT,0,true)&&
			next_event_is(reader_conn,EV_ABS,ABS_MT_TRACKING_ID,7,true)&&
			next_event_is(reader_conn,EV_ABS,ABS_MT_POSITION_X,540,true)&&
			next_event_is(reader_conn,EV_ABS,ABS_MT_POSITION_Y,1200,true),
			"injected touch events reach readers marked synthetic");
		drain(reader_conn);
		check(tap.count==7&&tap.events[2].value==540&&tap.events[3].value==1200&&
			tap.events[6].type==EV_SYN&&tap.events[6].code==SYN_REPORT&&
			tap.events[2].synthetic,
			"an injected frame reaches the input handlers a driver frame does");
		check(virtual->mt_tracking_id[0]==7&&
			MT_VALUE(virtual,0,ABS_MT_POSITION_X)==540&&
			MT_VALUE(virtual,0,ABS_MT_PRESSURE)==100&&
			test_bit_key(virtual,BTN_TOUCH),
			"injected touches keep their own multitouch slot state");
	}
	/* The real frame completes untouched by what was injected meanwhile. */
	input_mt_sync_frame(source);
	input_sync(source);
	check(source->mt_tracking_id[0]>=0&&source->mt_tracking_id[0]!=7&&
		MT_VALUE(source,0,ABS_MT_POSITION_X)==5&&
		MT_VALUE(source,0,ABS_MT_POSITION_Y)==6&&
		!test_bit_key(source,BTN_TOUCH),
		"a real finger and an injected one do not share slots or ids");
	{
		const struct touch_event move[]={
			{EV_ABS,ABS_MT_POSITION_X,600},{EV_ABS,ABS_MT_POSITION_Y,1300},
			{EV_SYN,SYN_REPORT,0},
		};
		check(!inject_many(owner_conn,owner,move,3)&&
			MT_VALUE(virtual,0,ABS_MT_POSITION_X)==600&&
			MT_VALUE(virtual,0,ABS_MT_POSITION_Y)==1300&&
			MT_VALUE(source,0,ABS_MT_POSITION_X)==5,
			"a move frame updates the held slot of the virtual device only");
	}
	{
		const struct touch_event bad_x[]={{EV_ABS,ABS_MT_POSITION_X,TOUCH_W},
			{EV_SYN,SYN_REPORT,0}};
		const struct touch_event bad_low[]={{EV_ABS,ABS_MT_POSITION_Y,-1},
			{EV_SYN,SYN_REPORT,0}};
		const struct touch_event bad_id[]={{EV_ABS,ABS_MT_TRACKING_ID,70000},
			{EV_SYN,SYN_REPORT,0}};
		const struct touch_event bad_slot[]={{EV_ABS,ABS_MT_SLOT,2},
			{EV_SYN,SYN_REPORT,0}};
		const struct touch_event unadvertised[]={{EV_ABS,ABS_X,10},
			{EV_SYN,SYN_REPORT,0}};
		const struct touch_event not_touch[]={{EV_ABS,ABS_Z,5},
			{EV_SYN,SYN_REPORT,0}};
		const struct touch_event rel[]={{EV_REL,REL_X,1}};
		const struct touch_event msc[]={{EV_MSC,MSC_SCAN,1}};
		const struct touch_event sw[]={{EV_SW,SW_LID,1}};
		const struct touch_event half[]={{EV_ABS,ABS_MT_POSITION_X,10}};
		const struct touch_event again[]={
			{EV_ABS,ABS_MT_POSITION_X,601},{EV_ABS,ABS_MT_POSITION_Y,1301},
			{EV_SYN,SYN_REPORT,0},
		};
		const struct touch_event not_owner[]={{EV_ABS,ABS_MT_POSITION_X,10},
			{EV_SYN,SYN_REPORT,0}};
		const struct touch_event midway[]={
			{EV_ABS,ABS_MT_POSITION_X,100},{EV_ABS,ABS_MT_POSITION_Y,100},
			{EV_ABS,ABS_MT_POSITION_X,TOUCH_W},{EV_SYN,SYN_REPORT,0},
		};
		check(inject_many(owner_conn,owner,bad_x,2)==EINVAL&&
			inject_many(owner_conn,owner,bad_low,2)==EINVAL&&
			inject_many(owner_conn,owner,bad_id,2)==EINVAL&&
			inject_many(owner_conn,owner,bad_slot,2)==EINVAL,
			"a value outside the device's own range is refused");
		check(MT_VALUE(virtual,0,ABS_MT_POSITION_X)==600,
			"a refused value is not clamped into the device");
		check(inject_many(owner_conn,owner,unadvertised,2)==EINVAL,
			"an axis the device does not advertise is refused");
		check(inject_many(owner_conn,owner,not_touch,2)==EINVAL,
			"an axis outside the touch set is refused");
		check(inject_many(owner_conn,owner,rel,1)==EINVAL&&
			inject_many(owner_conn,owner,msc,1)==EINVAL&&
			inject_many(owner_conn,owner,sw,1)==EINVAL,
			"other event types are still refused");
		seen=tap.count;
		check(inject_many(owner_conn,owner,half,1)==EINVAL&&tap.count==seen,
			"a touch frame that does not end in SYN_REPORT is refused");
		check(inject_many(owner_conn,owner,midway,4)==EINVAL&&tap.count==seen&&
			MT_VALUE(virtual,0,ABS_MT_POSITION_X)==600&&
			MT_VALUE(virtual,0,ABS_MT_POSITION_Y)==1300,
			"a batch failing midway applies nothing");
		check(inject_many(reader_conn,reader,not_owner,2)==EPERM&&
			set_axis(reader_conn,reader,ABS_MT_POSITION_X,10,0,5000)==EPERM&&
			grab(reader_conn,reader,true)==EPERM&&
			set_keycode(reader_conn,reader,0,0,true,false,KEY_A)==EPERM&&
			set_repeat(reader_conn,reader,300,50)==EPERM,
			"a non-owner of a virtual device can neither inject, SetAxis, Grab, SetKeycode nor SetRepeat");
		check(!inject_many(owner_conn,owner,again,3),
			"the owner is not blocked by a non-owner's attempts");
		check(!grab(owner_conn,owner,true)&&virtual->grab&&
			!grab(owner_conn,owner,false)&&!virtual->grab&&
			set_keycode(owner_conn,owner,0,0,true,false,KEY_A)!=EPERM&&
			set_repeat(owner_conn,owner,300,50)!=EPERM,
			"the owner of a virtual device keeps Grab, SetKeycode and SetRepeat");
	}
	check(set_axis(owner_conn,owner,ABS_MT_POSITION_X,10,0,5000)==EPERM,
		"SetAxis cannot change the ranges of a virtual device");
	/* The real one has its node; the virtual one serves ipcbus users alone. */
	check(source->evdev_data&&!virtual->evdev_data,
		"a virtual touchscreen has no evdev node, a real one has");
	{
		const struct touch_event lift[]={
			{EV_ABS,ABS_MT_TRACKING_ID,-1},{EV_KEY,BTN_TOUCH,0},
			{EV_SYN,SYN_REPORT,0},
		};
		check(!inject_many(owner_conn,owner,lift,3)&&
			virtual->mt_tracking_id[0]==-1&&!test_bit_key(virtual,BTN_TOUCH),
			"tracking id -1 lifts the touch");
	}
	{
		/* A 60 Hz swipe of one second must fit the injection limiter. */
		bool accepted=true;
		const struct touch_event frame[]={
			{EV_ABS,ABS_MT_POSITION_X,100},{EV_ABS,ABS_MT_POSITION_Y,100},
			{EV_SYN,SYN_REPORT,0},
		};
		for(unsigned i=0;i<60&&accepted;i++)
			accepted=!inject_many(owner_conn,owner,frame,3);
		check(accepted,"sixty move frames are not throttled by the limiter");
	}
	{
		/* A dying injector must not leave a finger on the glass. */
		const struct touch_event down[]={
			{EV_ABS,ABS_MT_SLOT,1},{EV_ABS,ABS_MT_TRACKING_ID,9},
			{EV_ABS,ABS_MT_POSITION_X,1},{EV_ABS,ABS_MT_POSITION_Y,1},
			{EV_KEY,BTN_TOUCH,1},{EV_SYN,SYN_REPORT,0},
		};
		int real_id=source->mt_tracking_id[0];
		check(!inject_many(owner_conn,owner,down,6)&&
			virtual->mt_tracking_id[1]==9,"hold a touch before closing the session");
		tap.count=0;
		ipcbus_kconn_destroy(owner_conn);
		owner_conn=NULL;
		check(input_wait_destroyed(owner,device),
			"closing the injecting session completes its asynchronous teardown");
		check(tap.count>=3&&tap.events[0].code==ABS_MT_SLOT&&
			tap.events[1].code==ABS_MT_TRACKING_ID&&tap.events[1].value==-1,
			"closing the injecting session lifts its held touch first");
		check(!input_find_device(VIRTUAL_NAME)&&
			ipcbus_kproperty_get(device,"Info",reply,sizeof(reply),&reply_len,
			NULL)==ENOENT,"the virtual device goes with its session");
		check(source->mt_tracking_id[0]==real_id&&real_id!=-1&&
			MT_VALUE(source,0,ABS_MT_POSITION_X)==5,
			"the late lift leaves the real finger alone");
		virtual=NULL;
	}
	{
		/* The device is removed under a held contact; the session then dies. */
		char s3[64]={0},d3[64]={0};
		const struct touch_event hold[]={
			{EV_ABS,ABS_MT_SLOT,0},{EV_ABS,ABS_MT_TRACKING_ID,3},
			{EV_ABS,ABS_MT_POSITION_X,2},{EV_ABS,ABS_MT_POSITION_Y,2},
			{EV_KEY,BTN_TOUCH,1},{EV_SYN,SYN_REPORT,0},
		};
		const struct touch_event more[]={
			{EV_ABS,ABS_MT_POSITION_X,3},{EV_SYN,SYN_REPORT,0},
		};
		input_dev*removed;
		if(check(!ipcbus_kconn_create(0,&creator_conn),"create a bus to race removal")&&
		   check(!create_virtual(creator_conn,path,s3,sizeof(s3),d3,sizeof(d3)),
		   "create a device to remove under a held contact")&&
		   check((removed=input_find_device(VIRTUAL_NAME))!=NULL,
		   "find the device to remove")){
			check(!inject_many(creator_conn,s3,hold,6)&&
				removed->mt_tracking_id[0]==3,"hold a contact on it");
			check(!input_unregister_device(removed),
				"remove the device while the contact is held");
			check(inject_many(creator_conn,s3,more,2)!=0,
				"injecting into a removed device fails instead of vanishing");
			ipcbus_kconn_destroy(creator_conn);
			creator_conn=NULL;
			check(input_wait_destroyed(s3,d3),
				"removed device session completes its asynchronous teardown");
			check(!input_find_device(VIRTUAL_NAME)&&ipcbus_kproperty_get(d3,"Info",
				reply,sizeof(reply),&reply_len,NULL)==ENOENT,
				"the removed device is gone and the dead session cleans up");
		}
	}
	{
		/* Positions without slots are not protocol B, and make no virtual device. */
		input_dev*flat=zalloc(sizeof(*flat));
		char fpath[64]={0},fs[64]={0},fd[64]={0};
		ipcbus_kconn*fconn=NULL;
		if(flat){
			flat->name="ipcbus-touch-noslot";
			flat->phys="ipcbus-touch-noslot/0";
			flat->kind=INPUT_DEVICE_TOUCHSCREEN;
			flat->id=(input_id){.bustype=BUS_VIRTUAL,.vendor=0x1209,.product=3};
			if(!input_set_abs_params(flat,ABS_MT_POSITION_X,0,99,0,0,0)&&
			   !input_set_abs_params(flat,ABS_MT_POSITION_Y,0,99,0,0,0)&&
			   !input_register_device(flat)&&!find_object(flat,fpath,sizeof(fpath))&&
			   !ipcbus_kconn_create(0,&fconn))
				check(create_virtual(fconn,fpath,fs,sizeof(fs),fd,sizeof(fd))==EINVAL&&
					!input_find_device(VIRTUAL_NAME),
					"a source with positions but no slots gets no virtual device");
			else check(false,"set up a slotless touch source");
			if(fconn)ipcbus_kconn_destroy(fconn);
			if(flat->registered)(void)input_unregister_device(flat);
			free(flat);
		}
	}
	{
		/* A real gamepad is its driver's as a real touchscreen is: events may be injected, nothing more. */
		input_dev*pad=zalloc(sizeof(*pad));
		char ppath[64]={0},psession[64]={0};
		ipcbus_kconn*pconn=NULL;
		if(pad){
			pad->name="ipcbus-gamepad";
			pad->phys="ipcbus-gamepad/0";
			pad->kind=INPUT_DEVICE_GAMEPAD;
			pad->id=(input_id){.bustype=BUS_VIRTUAL,.vendor=0x1209,.product=5};
			if(!input_set_capability(pad,EV_KEY,BTN_SOUTH)&&
			   !input_set_abs_params(pad,ABS_X,-100,100,0,0,0)&&
			   !input_set_abs_params(pad,ABS_Y,-100,100,0,0,0)&&
			   !input_register_device(pad)&&!find_object(pad,ppath,sizeof(ppath))&&
			   !ipcbus_kconn_create(0,&pconn)&&
			   !open_session(pconn,ppath,psession,sizeof(psession))){
				unsigned delay=pad->rep[REP_DELAY],period=pad->rep[REP_PERIOD];
				check(grab(pconn,psession,true)==EPERM&&!pad->grab&&
					set_keycode(pconn,psession,0,0x130,false,true,KEY_A)==EPERM&&
					set_axis(pconn,psession,ABS_X,0,-10,10)==EPERM&&
					pad->absinfo[ABS_X].minimum==-100&&pad->absinfo[ABS_X].maximum==100&&
					set_repeat(pconn,psession,300,40)==EPERM&&
					pad->rep[REP_DELAY]==delay&&pad->rep[REP_PERIOD]==period,
					"a real gamepad can be neither grabbed, remapped, re-ranged nor retimed");
				check(!inject(pconn,psession,EV_KEY,BTN_SOUTH,1)&&
					!inject(pconn,psession,EV_SYN,SYN_REPORT,0)&&test_bit_key(pad,BTN_SOUTH),
					"an authorized session still injects a button into it");
				check(!inject(pconn,psession,EV_KEY,BTN_SOUTH,0)&&
					!inject(pconn,psession,EV_SYN,SYN_REPORT,0)&&!test_bit_key(pad,BTN_SOUTH),
					"and releases it");
			}
			else check(false,"set up a real gamepad and a session on it");
			if(pconn)ipcbus_kconn_destroy(pconn);
			/* The session reads the device as it goes; it is freed once that is done. */
			for(unsigned wait=0;wait<40&&psession[0]&&ipcbus_kproperty_get(psession,
			    "State",reply,sizeof(reply),&reply_len,NULL)!=ENOENT;wait++)
				task_msleep(50);
			if(pad->registered)(void)input_unregister_device(pad);
			free(pad);
		}
	}
	{
		/* An event that goes nowhere is reported to the injector, not dropped. */
		static input_handler grabber,injector;
		char ps[64]={0},pd[64]={0};
		ipcbus_kconn*pconn=NULL;
		input_dev*pdev;
		grabber=(input_handler){.match=touch_tap_match,.event_data=touch_tap_event,
			.data=&tap};
		injector=grabber;
		if(check(!ipcbus_kconn_create(0,&pconn),"create a bus for the drop test")&&
		   check(!create_virtual(pconn,path,ps,sizeof(ps),pd,sizeof(pd)),
		   "create a device for the drop test")&&
		   check((pdev=input_find_device(VIRTUAL_NAME))!=NULL,"find it")){
			tap.dev=pdev;
			if(check(!input_register_handler(&grabber)&&
			   !input_register_handler(&injector),"register two handlers")){
				check(!input_grab_device(pdev,&grabber)&&
					input_inject_event_owned(pdev,&injector,NULL,EV_SYN,SYN_REPORT,0)==
					EBUSY,"an injection refused by another's grab is reported");
				(void)input_release_device(pdev,&grabber);
				check(!input_inject_event_owned(pdev,&injector,NULL,EV_SYN,
					SYN_REPORT,0),"and accepted once the grab is gone");
				(void)input_unregister_handler(&injector);
				check(input_inject_event_owned(pdev,&injector,NULL,EV_SYN,
					SYN_REPORT,0)!=0,"an unregistered source is told so");
				(void)input_unregister_handler(&grabber);
			}
			tap.dev=NULL;
		}
		if(pconn)ipcbus_kconn_destroy(pconn);
		check(input_wait_destroyed(ps,pd),
			"drop-test session completes its asynchronous teardown");
	}
	{
		/* Limits per owner and for the system, and nothing leaked after. */
		ipcbus_kconn*conns[3]={NULL,NULL,NULL};
		char ls[64],ld[64];
		unsigned made=0;
		bool all_conns=true;
		for(unsigned i=0;i<3;i++)
			all_conns=all_conns&&!ipcbus_kconn_create(0,&conns[i]);
		if(check(all_conns,"create buses for the limit test")){
			for(unsigned i=0;i<4;i++)made+=!create_virtual(conns[0],path,ls,sizeof(ls),
				ld,sizeof(ld));
			check(made==4&&create_virtual(conns[0],path,ls,sizeof(ls),ld,
				sizeof(ld))==EBUSY,"one owner holds at most four virtual devices");
			made=0;
			for(unsigned i=0;i<4;i++)made+=!create_virtual(conns[1],path,ls,sizeof(ls),
				ld,sizeof(ld));
			check(made==4&&create_virtual(conns[2],path,ls,sizeof(ls),ld,
				sizeof(ld))==EBUSY,"all owners together hold at most eight");
		}
		for(unsigned i=0;i<3;i++)if(conns[i])ipcbus_kconn_destroy(conns[i]);
		check(input_wait_destroyed(NULL,NULL),
			"closing the owners returns every place and removes every device");
		if(check(!ipcbus_kconn_create(0,&creator_conn),"create a bus after the limit test"))
			check(!create_virtual(creator_conn,path,ls,sizeof(ls),ld,sizeof(ld)),
				"a place is free again after the owners closed");
		if(creator_conn){
			ipcbus_kconn_destroy(creator_conn);
			creator_conn=NULL;
			check(input_wait_destroyed(ls,ld),
				"the post-limit creator completes its asynchronous teardown");
		}
	}
	for(unsigned scenario=0;scenario<2;scenario++){
		/* An injector at full speed while its device is removed, or its session revoked. */
		static struct inject_race race;
		char rs[64]={0},rd[64]={0};
		const struct touch_event frame[]={
			{EV_ABS,ABS_MT_POSITION_X,100},{EV_ABS,ABS_MT_POSITION_Y,100},
			{EV_SYN,SYN_REPORT,0},
		};
		task*worker;
		int result=0;
		memset(&race,0,sizeof(race));
		if(!check(!ipcbus_kconn_create(0,&race.conn),"create a racing bus")||
		   !check(!create_virtual(race.conn,path,rs,sizeof(rs),rd,sizeof(rd)),
		   "create a device to race"))
			goto race_done;
		strcpy(race.path,rs);
		{
			const struct touch_event down[]={
				{EV_ABS,ABS_MT_SLOT,0},{EV_ABS,ABS_MT_TRACKING_ID,1},
				{EV_ABS,ABS_MT_POSITION_X,100},{EV_ABS,ABS_MT_POSITION_Y,100},
				{EV_SYN,SYN_REPORT,0},
			};
			check(!inject_many(race.conn,rs,down,5),"hold a contact for the race");
		}
		{
			ipcbus_writer w;
			const void*data;
			size_t length;
			ipcbus_writer_init(&w,NULL,0);
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"events");ipcbus_write_array_begin(&w);
			for(unsigned i=0;i<3;i++){
				ipcbus_write_map_begin(&w);
				ipcbus_write_key(&w,"type");ipcbus_write_int(&w,frame[i].type);
				ipcbus_write_key(&w,"code");ipcbus_write_int(&w,frame[i].code);
				ipcbus_write_key(&w,"value");ipcbus_write_int(&w,frame[i].value);
				ipcbus_write_map_end(&w);
			}
			ipcbus_write_array_end(&w);
			ipcbus_write_map_end(&w);
			if(finish(&w,&data,&length)||length>sizeof(race.request)){
				check(false,"build the racing frame");
				goto race_done;
			}
			memcpy(race.request,data,length);
			race.length=length;
		}
		completion_init(&race.start,"input-inject-race");
		worker=task_create_kernel_ex("input-inject-race",inject_race_main,&race,
			TASK_PRIORITY_DEFAULT,false);
		if(!check(worker&&!task_start(worker),"start the injecting task"))goto race_done;
		complete_all(&race.start);
		if(scenario==0){
			input_dev*racing=input_find_device(VIRTUAL_NAME);
			if(racing)(void)input_unregister_device(racing);
		}else (void)revoke_session(race.conn,rs);
		(void)task_join(worker,&result);
		check(race.done,"the injecting task ends while the device is removed or revoked");
		if(scenario==0)check(race.last!=0,
			"an injector racing a removal is refused, not lost");
race_done:
		if(race.conn)ipcbus_kconn_destroy(race.conn);
		check(input_wait_destroyed(rs,rd),
			"the raced session completes its asynchronous teardown");
		check(!input_find_device(VIRTUAL_NAME),
			"nothing of the raced device is left behind");
	}
	{
		/* A creator that dies right away leaves no device behind. */
		char s2[64]={0},d2[64]={0};
		if(check(!ipcbus_kconn_create(0,&creator_conn),"create a short lived bus")&&
		   check(!create_virtual(creator_conn,path,s2,sizeof(s2),d2,sizeof(d2)),
		   "create a second virtual device")){
			ipcbus_kconn_destroy(creator_conn);
			creator_conn=NULL;
			check(input_wait_destroyed(s2,d2),
				"the short-lived creator completes its asynchronous teardown");
			check(!input_find_device(VIRTUAL_NAME),
				"a virtual device does not outlive its creator");
		}
	}
	{
		/* A refused queueing of the destruction must not leak what it frees. */
		ipcbus_kconn*refused=NULL;
		char s4[64]={0},d4[64]={0};
		if(check(!ipcbus_kconn_create(0,&refused),"create a bus whose destruction is refused")&&
		   check(!create_virtual(refused,path,s4,sizeof(s4),d4,sizeof(d4)),
		   "create a device whose destruction is refused")){
			/* The session's queueing is refused; its task still runs it. */
			input_ipcbus_test_refuse_destroy(s4,1,0);
			ipcbus_kconn_destroy(refused);
			for(unsigned wait=0;wait<40&&input_find_device(VIRTUAL_NAME);wait++)
				task_msleep(50);
			input_ipcbus_test_refuse_destroy(NULL,0,0);
			check(!input_find_device(VIRTUAL_NAME)&&
				ipcbus_kproperty_get(d4,"Info",reply,sizeof(reply),&reply_len,
				NULL)==ENOENT&&
				ipcbus_kproperty_get(s4,"State",reply,sizeof(reply),&reply_len,
				NULL)==ENOENT,
				"a refused queueing still destroys the session and its virtual device");
		}
		{
			/*
			 * Neither the queue nor a task runs it: it is kept, and asked for again
			 * by a timer while nothing else happens. The refusals outlast the first
			 * attempts of the timer, so what holds it is the retry, not the lack of one.
			 */
			ipcbus_kconn*stuck=NULL;
			char s5[64]={0},d5[64]={0};
			if(check(!ipcbus_kconn_create(0,&stuck),"create a bus whose destruction nothing can run")&&
			   check(!create_virtual(stuck,path,s5,sizeof(s5),d5,sizeof(d5)),
			   "create a device whose destruction nothing can run")){
				input_ipcbus_test_refuse_destroy(s5,64,64);
				ipcbus_kconn_destroy(stuck);
				for(unsigned wait=0;wait<400&&!input_ipcbus_test_stranded();wait++)
					task_msleep(5);
				check(input_ipcbus_test_stranded()==1&&input_find_device(VIRTUAL_NAME)&&
					ipcbus_kproperty_get(d5,"Info",reply,sizeof(reply),&reply_len,NULL)==0,
					"a destruction nothing could run is kept, and its device with it");
				task_msleep(700);
				check(ipcbus_kproperty_get(d5,"Info",reply,sizeof(reply),&reply_len,NULL)==0,
					"it is still kept after the timer's attempts were refused too");
				input_ipcbus_test_refuse_destroy(NULL,0,0);
				for(unsigned wait=0;wait<200&&ipcbus_kproperty_get(d5,"Info",reply,
				    sizeof(reply),&reply_len,NULL)!=ENOENT;wait++)
					task_msleep(50);
				check(!input_ipcbus_test_stranded()&&
					ipcbus_kproperty_get(d5,"Info",reply,sizeof(reply),&reply_len,NULL)==ENOENT&&
					ipcbus_kproperty_get(s5,"State",reply,sizeof(reply),&reply_len,NULL)==ENOENT,
					"with nothing asked for, the timer runs it again and frees the session");
				for(unsigned wait=0;wait<40&&input_find_device(VIRTUAL_NAME);wait++)
					task_msleep(50);
			}
		}
		{
			/* Asking for a device runs a kept destruction at once, without waiting for the timer. */
			ipcbus_kconn*stuck=NULL,*asking=NULL;
			char s7[64]={0},d7[64]={0},s8[64]={0},d8[64]={0};
			if(check(!ipcbus_kconn_create(0,&stuck),"create a bus whose destruction is kept")&&
			   check(!create_virtual(stuck,path,s7,sizeof(s7),d7,sizeof(d7)),
			   "create a device whose destruction is kept")){
				input_ipcbus_test_refuse_destroy(s7,1,1);
				ipcbus_kconn_destroy(stuck);
				for(unsigned wait=0;wait<400&&!input_ipcbus_test_stranded();wait++)
					task_msleep(5);
				input_ipcbus_test_refuse_destroy(NULL,0,0);
				if(check(!ipcbus_kconn_create(0,&asking),"create a bus that asks for a device")&&
				   check(!create_virtual(asking,path,s8,sizeof(s8),d8,sizeof(d8)),
				   "ask for a device while a destruction is kept"))
					check(!input_ipcbus_test_stranded(),
						"the kept destruction is asked for again by the request");
				for(unsigned wait=0;wait<40&&ipcbus_kproperty_get(d7,"Info",reply,
				    sizeof(reply),&reply_len,NULL)!=ENOENT;wait++)
					task_msleep(50);
				check(ipcbus_kproperty_get(d7,"Info",reply,sizeof(reply),&reply_len,NULL)==ENOENT&&
					ipcbus_kproperty_get(s7,"State",reply,sizeof(reply),&reply_len,NULL)==ENOENT,
					"and frees its session");
				if(asking)ipcbus_kconn_destroy(asking);
				for(unsigned wait=0;wait<40&&input_find_device(VIRTUAL_NAME);wait++)
					task_msleep(50);
			}
		}
		{
			/* An object whose release nothing could run is kept alike, and run again on the next ask. */
			input_dev*gone=zalloc(sizeof(*gone));
			char gpath[64]={0},gs[64]={0},gd[64]={0};
			ipcbus_kconn*asking=NULL;
			if(gone){
				gone->name="ipcbus-touch-release";
				gone->phys="ipcbus-touch-release/0";
				gone->kind=INPUT_DEVICE_TOUCHSCREEN;
				gone->id=(input_id){.bustype=BUS_VIRTUAL,.vendor=0x1209,.product=4};
				if(!input_set_abs_params(gone,ABS_MT_POSITION_X,0,99,0,0,0)&&
				   !input_set_abs_params(gone,ABS_MT_POSITION_Y,0,99,0,0,0)&&
				   !input_register_device(gone)&&!find_object(gone,gpath,sizeof(gpath))){
					input_ipcbus_test_refuse_destroy(gpath,1,1);
					check(!input_unregister_device(gone),"remove a device whose object release is refused");
					for(unsigned wait=0;wait<400&&!input_ipcbus_test_stranded();wait++)
						task_msleep(5);
					check(input_ipcbus_test_stranded()==1,"an object release nothing could run is kept");
					input_ipcbus_test_refuse_destroy(NULL,0,0);
					if(check(!ipcbus_kconn_create(0,&asking),"create a bus that asks for a device")&&
					   check(!create_virtual(asking,path,gs,sizeof(gs),gd,sizeof(gd)),
					   "ask for a device while an object release is kept"))
						check(!input_ipcbus_test_stranded(),
							"the kept object release is asked for again when another is");
					if(asking)ipcbus_kconn_destroy(asking);
					for(unsigned wait=0;wait<40&&input_find_device(VIRTUAL_NAME);wait++)
						task_msleep(50);
				}
				else check(false,"set up a touch source whose object is released");
				if(gone->registered)(void)input_unregister_device(gone);
				free(gone);
			}
		}
		{
			/* Its place is free again, or the system's eight are not all made. */
			ipcbus_kconn*full[2]={NULL,NULL};
			unsigned made=0;
			for(unsigned i=0;i<ARRAY_SIZE(full);i++){
				if(ipcbus_kconn_create(0,&full[i]))break;
				for(unsigned j=0;j<4;j++){
					char ls[64]={0},ld[64]={0};
					made+=!create_virtual(full[i],path,ls,sizeof(ls),ld,sizeof(ld));
				}
			}
			check(made==8,"the place of a refused destruction is free again");
			for(unsigned i=0;i<ARRAY_SIZE(full);i++)
				if(full[i])ipcbus_kconn_destroy(full[i]);
			for(unsigned wait=0;wait<40&&input_find_device(VIRTUAL_NAME);wait++)
				task_msleep(50);
		}
	}
out:
	if(consumer_registered)(void)input_unregister_handler(&consumer);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(creator_conn)ipcbus_kconn_destroy(creator_conn);
	if(other_conn)ipcbus_kconn_destroy(other_conn);
	if(owner_conn)ipcbus_kconn_destroy(owner_conn);
	if(reader_conn)ipcbus_kconn_destroy(reader_conn);
	if(source){
		if(source->registered)(void)input_unregister_device(source);
		free(source);
	}
}

static int ipcbus_input_selftest(void){
	passed=failed=0;
	inject_authority_tests();
	input_tests();
	touch_tests();
	log_info("IPCBUS input object self test done: %u passed, %u failed",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_input_objects,"ipcbus-input",
	"IPCBUS input device and session objects",
	ipcbus_input_selftest,SELFTEST_DEFAULT);
