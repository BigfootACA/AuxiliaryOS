/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-hid-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/core/cmdline.h>
#include<kernel/ns/capable.h>
#include<kernel/task/perm.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/video/kiosk-guard.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include"../../drivers/interaction/input/hid/hid.h"


static unsigned passed,failed;
static uint64_t reply[16384];
static size_t reply_len;
static uint8_t request_data[8192]__attribute__((aligned(8)));

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int lookup_method(const char*path,const char*name,uid_t uid,uint64_t caps){
	ipcbus_method*m=NULL;
	perm_cred cred={.uid=uid,.caps=caps};
	security_subject_capture(NULL,&cred.security);
	int r=ipcbus_call_lookup(path,name,&cred,&m);
	if(!r)ipcbus_method_put(m);
	return r;
}

static int call(ipcbus_kconn*conn,const char*path,const char*name,
	const void*request,size_t request_len,size_t*out_len){
	int32_t status=0;
	int r=selftest_wait_call(conn,path,name,request,request_len,reply,
		sizeof(reply),out_len,&status,0);
	if(out_len)reply_len=*out_len;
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

static uint8_t property_value[8192];

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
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

static int open_session(ipcbus_kconn*conn,const char*path,char*out,
	size_t size,uint64_t*instance){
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
	int64_t number;
	if(!created||strlen(created)>=size)return ENAMETOOLONG;
	if(!ipcbus_view_int(ipcbus_view_get(root,"instance"),&number)||number<=0)
		return EBADMSG;
	strcpy(out,created);
	if(instance)*instance=(uint64_t)number;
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

typedef struct hid_event_row{
	int64_t sequence,report_id;
	uint64_t timestamp_ns;
	uint8_t data[64];
	size_t length;
}hid_event_row;

static int recv_event(ipcbus_kconn*conn,hid_event_row*out){
	for(unsigned attempt=0;attempt<16;attempt++){
		struct ipcbus_recv_ent ent;
		size_t got=0;
		int r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type==IPCBUS_MSG_EVENT){
			ipcbus_view view=ipcbus_kconn_value(conn,&ent);
			const uint8_t*blob;
			size_t blob_length=0;
			int64_t timestamp;
			blob=ipcbus_view_blob(ipcbus_view_get(view,"data"),&blob_length);
			r=!ipcbus_view_int(ipcbus_view_get(view,"sequence"),&out->sequence)||
			   !ipcbus_view_int(ipcbus_view_get(view,"report_id"),&out->report_id)||
			   !ipcbus_view_int(ipcbus_view_get(view,"monotonic_ns"),&timestamp)||
			   !blob||blob_length>sizeof(out->data)?EBADMSG:0;
			if(!r){
				memcpy(out->data,blob,blob_length);
				out->length=blob_length;
				out->timestamp_ns=(uint64_t)timestamp;
			}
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

static int get_report(ipcbus_kconn*conn,const char*path,const char*type,
	int id,int length,uint8_t*out,size_t*out_length){
	ipcbus_writer w;
	const void*data;
	size_t size;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,type);
	ipcbus_write_key(&w,"report_id");ipcbus_write_int(&w,id);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,length);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&size)))return r;
	if((r=call(conn,path,"GetReport",data,size,&size)))return r;
	const uint8_t*blob=ipcbus_view_blob(ipcbus_view_root(reply,reply_len,NULL),
		out_length);
	if(!blob)return EBADMSG;
	memcpy(out,blob,*out_length);
	return 0;
}

static void drain_hid(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t count=0;
	while(!ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&count)&&count){
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&count);
		}
	}
}

static bool no_hid_event(ipcbus_kconn*conn){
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

static int set_report(ipcbus_kconn*conn,const char*path,const char*type,
	int id,const uint8_t*data,size_t length,size_t*written){
	ipcbus_writer w;
	const void*request;
	size_t size;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,type);
	ipcbus_write_key(&w,"report_id");ipcbus_write_int(&w,id);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,data,length);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&request,&size)))return r;
	if((r=call(conn,path,"SetReport",request,size,&size)))return r;
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),
	   "written"),&value))return EBADMSG;
	if(written)*written=(size_t)value;
	return 0;
}

static int write_report(ipcbus_kconn*conn,const char*path,const uint8_t*data,
	size_t length,size_t*written){
	ipcbus_writer w;
	const void*request;
	size_t size;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,data,length);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&request,&size)))return r;
	if((r=call(conn,path,"Write",request,size,&size)))return r;
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),
	   "written"),&value))return EBADMSG;
	if(written)*written=(size_t)value;
	return 0;
}

static int close_session(ipcbus_kconn*conn,const char*path,uint64_t instance){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(conn,path,"Close",data,length,&length);
	return r;
}

static bool bus_descriptor_matches(const uint8_t*descriptor,size_t length){
	file*directory=NULL;
	bool found=false;
	if(file_open(NULL,&directory,"/sys/bus/hid/devices",FILE_READ|FILE_DIR))
		return false;
	for(size_t pos=0;!found;){
		static char name[128],path[192],value[512];
		size_t size=0,got=0;
		if(file_readdir(directory,&pos,name,sizeof(name)))break;
		if(snprintf(path,sizeof(path),
		   "/sys/bus/hid/devices/%s/report_descriptor",name)>=sizeof(path))
			continue;
		file*opened=NULL;
		if(file_open(NULL,&opened,path,FILE_READ))continue;
		if(!file_get_size(opened,&size)&&size==length&&
		   !file_read(opened,value,size,&got)&&got==size&&
		   !memcmp(value,descriptor,size))found=true;
		file_unref(opened);
	}
	file_unref(directory);
	return found;
}

static bool class_descriptor_matches(const uint8_t*descriptor,size_t length){
	for(unsigned minor=0;minor<64;minor++){
		char path[128];
		if(snprintf(path,sizeof(path),
		   "/sys/class/hidraw/hidraw%u/device/report_descriptor",minor)>=
		   (int)sizeof(path))return false;
		file*opened=NULL;
		char value[512];
		size_t size=0,got=0;
		if(file_open(NULL,&opened,path,FILE_READ))continue;
		if(!file_get_size(opened,&size)&&size==length&&length<=sizeof(value)&&
		   !file_read(opened,value,length,&got)&&got==length&&
		   !memcmp(value,descriptor,length)){
			file_unref(opened);
			return true;
		}
		file_unref(opened);
	}
	return false;
}

static bool hidraw_nodes_private(void)
{
	perm_cred cred = {.uid = 1000, .gid = 1000};
	bool found = false, good = true;
	security_subject_capture(NULL,&cred.security);
	for (unsigned minor = 0; minor < 64; minor++) {
		char path[32];
		file *node = NULL;
		file_perm perm;
		snprintf(path, sizeof(path), "/dev/hidraw%u", minor);
		if (file_open(NULL, &node, path, FILE_PATH))
			continue;
		found = true;
		if (file_get_perm(node, &perm))
			good = false;
		else {
			if (perm.uid || perm.gid || (perm.mode & 0777) != 0600)
				good = false;
			file_perm_fini(&perm);
		}
		if (file_permission_cred(node, &cred, PERM_READ) != EACCES ||
		    file_permission_cred(node, &cred, PERM_WRITE) != EACCES)
			good = false;
		file_unref(node);
	}
	return found && good;
}

static bool report_row(ipcbus_view rows,int64_t id,const char*type,
	int64_t length){
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		int64_t row_id,row_length;
		const char*row_type=ipcbus_view_string(ipcbus_view_get(row,"type"),NULL);
		if(ipcbus_view_int(ipcbus_view_get(row,"id"),&row_id)&&row_id==id&&
		   row_type&&!strcmp(row_type,type)&&
		   ipcbus_view_int(ipcbus_view_get(row,"length_bytes"),&row_length)&&
		   row_length==length)return true;
	}
	return false;
}

static file*open_hidraw_fixture(void){
	for(unsigned minor=0;minor<64;minor++){
		char path[32];
		file*fo=NULL;
		if(snprintf(path,sizeof(path),"/dev/hidraw%u",minor)>=(int)sizeof(path))
			continue;
		if(!file_open(NULL,&fo,path,FILE_READ|FILE_NONBLOCK))return fo;
	}
	return NULL;
}

static void kiosk_hid_behavior_test(ipcbus_kconn*owner,hid_device*hid,
	const char*session){
	ipcbus_kconn*prefix=owner,*stale=NULL,*held=NULL;
	ipcbus_ksub*subscription=NULL,*stale_subscription=NULL,*held_subscription=NULL;
	char object_path[160],stale_session[160],held_session[160];
	uint64_t stale_instance,held_instance;
	file*raw=NULL;
	uint8_t report[2]={1,0x6a},buffer[sizeof(report)];
	hid_event_row event;
	size_t read=0;
	int r;
	if(cmdline_lookup("kiosk_guard_behavior_test")<0)return;
	check(!hid_ipcbus_path(hid,object_path,sizeof(object_path)),
		"resolve the HID object path for owner-bound observers");
	r=file_open(NULL,&raw,"/dev/hidraw0",FILE_READ|FILE_NONBLOCK);
	if(r)raw=open_hidraw_fixture();
	check(raw!=NULL,"open a real hidraw endpoint before kiosk transition");
	check(!ipcbus_kconn_subscribe_ex(prefix,"/kernel/hid",NULL,
		IPCBUS_REG_PREFIX,2,&subscription),
		"subscribe to every HID Events channel through the production prefix path");
	check(!ipcbus_kconn_create(0,&stale)&&
		!open_session(stale,object_path,stale_session,sizeof(stale_session),
			&stale_instance)&&
		!ipcbus_kconn_subscribe_ex(stale,stale_session,NULL,
			IPCBUS_REG_PREFIX,3,&stale_subscription),
		"create an owner-bound second prefix observer that retains a stale queue");
	drain_hid(prefix);
	check(!hid_input_report(hid,report,sizeof(report)),
		"deliver a HID report before kiosk transition");
	check(!recv_event(prefix,&event),
		"prefix observer receives the HID event before transition");
	check(stale&&!recv_event(stale,&event),
		"a second prefix observer receives the HID event before transition");
	check(!ipcbus_kconn_create(0,&held)&&
		!open_session(held,object_path,held_session,sizeof(held_session),
			&held_instance)&&
		!ipcbus_kconn_subscribe_ex(held,held_session,NULL,
			IPCBUS_REG_PREFIX,4,&held_subscription),
		"create an owner-bound prefix observer whose queue survives until transition");
	drain_hid(prefix);
	if(raw){
		check(file_read(raw,buffer,sizeof(buffer),&read)==0&&read==sizeof(buffer),
			"hidraw read succeeds before kiosk transition");
		read=0;
	}
	check(!hid_input_report(hid,report,sizeof(report)),
		"queue a HID report for the transition fence");
	check(!recv_event(prefix,&event),
		"deliver the queued HID report before transition");
	check(!hid_input_report(hid,report,sizeof(report)),
		"queue a second HID report for the transition fence");
	check(!kiosk_guard_boot_unavailable(),
		"production kiosk transition fences HID and hidraw");
	check(no_hid_event(prefix),
		"transition clears the active prefix HID queue");
	check(stale&&no_hid_event(stale),
		"transition clears the stale prefix HID queue");
	check(held&&no_hid_event(held),
		"transition clears a second prefix HID queue before revoke returns");
	ipcbus_view state;
	r=get(session,"State",&state);
	check(r==EPERM||r==ENOENT,
		"HID session state is denied after kiosk transition");
out:
	if(raw)file_unref(raw);
	if(held_subscription)ipcbus_ksub_destroy(held_subscription);
	if(held)ipcbus_kconn_destroy(held);
	if(stale_subscription)ipcbus_ksub_destroy(stale_subscription);
	if(stale)ipcbus_kconn_destroy(stale);
	if(subscription)ipcbus_ksub_destroy(subscription);
}

static unsigned fake_writes;
static unsigned fake_last_type;
static unsigned fake_last_id;
static size_t fake_last_length;
static uint8_t fake_last_data[64];

static int fake_raw_request(hid_device*hid,unsigned id,uint8_t*data,size_t len,
	unsigned type,bool get,size_t*actual){
	(void)hid;
	if(get){
		for(size_t i=1;i<len;i++)data[i]=(uint8_t)(0x40U+i);
		*actual=len;
		return 0;
	}
	if(len>sizeof(fake_last_data))return EOVERFLOW;
	fake_writes++;
	fake_last_type=type;
	fake_last_id=id;
	fake_last_length=len;
	memcpy(fake_last_data,data,len);
	*actual=len;
	return 0;
}

static const struct hid_ll_driver fake_transport={.raw_request=fake_raw_request};

static const uint8_t descriptor[]={
	0x05,0x01,0x09,0x06,0xa1,0x01,
	0x85,0x01,0x05,0x07,0x19,0xe0,0x29,0xe7,0x15,0x00,0x25,0x01,
	0x75,0x01,0x95,0x08,0x81,0x02,
	0x85,0x02,0x05,0x08,0x19,0x01,0x29,0x05,0x15,0x00,0x25,0x01,
	0x75,0x01,0x95,0x05,0x91,0x02,0x95,0x01,0x75,0x03,0x91,0x01,
	0x85,0x03,0x06,0x00,0xff,0x09,0x01,0x15,0x00,0x26,0xff,0x00,
	0x75,0x08,0x95,0x08,0xb1,0x02,
	0xc0,
};

static const uint8_t input_only_descriptor[]={
	0x05,0x01,0x09,0x06,0xa1,0x01,
	0x05,0x07,0x19,0xe0,0x29,0xe7,0x15,0x00,0x25,0x01,
	0x75,0x01,0x95,0x08,0x81,0x02,
	0xc0,
};

static ipcbus_kconn*new_conn(void){
	ipcbus_kconn*conn=NULL;
	return ipcbus_kconn_create(0,&conn)?NULL:conn;
}

static int recv_generation(ipcbus_kconn*conn,int64_t*out){
	for(unsigned attempt=0;attempt<16;attempt++){
		struct ipcbus_recv_ent ent;
		size_t got=0;
		int r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type==IPCBUS_MSG_EVENT){
			r=ipcbus_view_int(ipcbus_view_get(ipcbus_kconn_value(conn,&ent),
				"generation"),out)?0:EBADMSG;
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

// counts what conn was told of names coming and going
static void name_counts(ipcbus_kconn*conn,unsigned*ups,unsigned*hangups){
	struct ipcbus_recv_ent ent;
	size_t got;
	*ups=*hangups=0;
	while(!ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&got)&&got){
		if(ent.type==IPCBUS_MSG_UP)(*ups)++;
		if(ent.type==IPCBUS_MSG_HANGUP)(*hangups)++;
		if(ent.off!=IPCBUS_OFF_NONE)
			(void)ipcbus_kconn_recv(conn,&ent.handle,1,NULL,0,0,&got);
	}
}

static int late_bound_method(ipcbus_kcall*call,void*priv){
	(void)call;(void)priv;
	return 0;
}

// a name watched on its own, bound to a bus after it appeared
static __attribute__((noinline)) void late_binding_watch_test(void){
	static const char path[]="/kernel/tests/ipcbus-late";
	ipcbus_kconn*owner=NULL,*outsider=NULL;
	ipcbus_ksub*mine=NULL,*theirs=NULL;
	ipcbus_kmethod*method=NULL;
	unsigned ups,hangups;
	if(!check(!ipcbus_kconn_create(0,&owner)&&!ipcbus_kconn_create(0,&outsider)&&
		!ipcbus_kmethod_create(path,"Late",late_bound_method,NULL,&method)&&
		!ipcbus_kconn_subscribe_ex(owner,path,"Late",IPCBUS_REG_METHOD,0,&mine)&&
		!ipcbus_kconn_subscribe_ex(outsider,path,"Late",IPCBUS_REG_METHOD,0,&theirs),
		"watch a method which is not bound yet"))goto out;
	name_counts(owner,&ups,&hangups);
	name_counts(outsider,&ups,&hangups);
	check(ups==1&&!hangups,"an unbound method is announced to a watcher of its name");
	ipcbus_kmethod_set_owner_bus(method,ipcbus_kconn_id(owner));
	name_counts(outsider,&ups,&hangups);
	check(!ups&&hangups==1,"binding takes the name from another bus");
	name_counts(owner,&ups,&hangups);
	check(!ups&&!hangups,"binding leaves the name with its owner");
	ipcbus_kmethod_set_owner_bus(method,ipcbus_kconn_id(outsider));
	name_counts(outsider,&ups,&hangups);
	check(ups==1&&!hangups,"binding a name to a bus announces it there");
	name_counts(owner,&ups,&hangups);
	check(!ups&&hangups==1,"and takes it from the bus which had it");
	ipcbus_kmethod_set_owner_bus(method,ipcbus_kconn_id(outsider));
	name_counts(outsider,&ups,&hangups);
	check(!ups&&!hangups,"binding to the same bus again says nothing");
	ipcbus_kmethod_set_owner_bus(method,0);
	name_counts(owner,&ups,&hangups);
	check(ups==1&&!hangups,"unbinding gives the name back");
	ipcbus_kmethod_set_owner_bus(method,ipcbus_kconn_id(owner));
	name_counts(outsider,&ups,&hangups);
	check(!ups&&hangups==1,"binding it again takes it away again");
	name_counts(owner,&ups,&hangups);
	ipcbus_kmethod_destroy(method);
	method=NULL;
	name_counts(outsider,&ups,&hangups);
	check(!ups&&!hangups,"another bus hears nothing more of a bound method");
	name_counts(owner,&ups,&hangups);
	check(!ups&&hangups==1,"the owner hears its method leave");
out:
	if(method)ipcbus_kmethod_destroy(method);
	if(mine)ipcbus_ksub_destroy(mine);
	if(theirs)ipcbus_ksub_destroy(theirs);
	if(owner)ipcbus_kconn_destroy(owner);
	if(outsider)ipcbus_kconn_destroy(outsider);
}

// a bus set as a property's peer keeps the name through a change of owner
static __attribute__((noinline)) void peer_binding_watch_test(void){
	static const char path[]="/kernel/tests/ipcbus-late";
	ipcbus_kconn*owner=NULL,*heir=NULL,*peer=NULL,*next=NULL;
	ipcbus_ksub*watch=NULL,*later=NULL;
	ipcbus_kproperty*property=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length;
	unsigned ups,hangups;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,1);
	if(!check(!finish(&w,&data,&length)&&
		!ipcbus_kconn_create(0,&owner)&&!ipcbus_kconn_create(0,&heir)&&!ipcbus_kconn_create(0,&peer)&&
		!ipcbus_kproperty_create(path,"Peer",IPCBUS_PROP_READONLY,data,length,NULL,NULL,&property),
		"create a property with an owner and a peer"))goto out;
	check(!ipcbus_kconn_create(0,&next)&&
		!ipcbus_kconn_subscribe_ex(next,path,"Peer",IPCBUS_REG_PROPERTY,0,&later),
		"one who is not the peer yet watches it");
	ipcbus_kproperty_set_owner_bus(property,ipcbus_kconn_id(owner));
	ipcbus_kproperty_set_peer_bus(property,ipcbus_kconn_id(peer));
	check(!ipcbus_kconn_subscribe_ex(peer,path,"Peer",IPCBUS_REG_PROPERTY,0,&watch),
		"the peer watches the property");
	name_counts(peer,&ups,&hangups);
	ipcbus_kproperty_set_owner_bus(property,ipcbus_kconn_id(heir));
	name_counts(peer,&ups,&hangups);
	check(!ups&&!hangups,"the peer keeps the name through a new owner");
	name_counts(next,&ups,&hangups);
	ipcbus_kproperty_set_peer_bus(property,ipcbus_kconn_id(next));
	name_counts(next,&ups,&hangups);
	check(ups==1&&!hangups,"a bus made the peer is shown the name");
	name_counts(peer,&ups,&hangups);
	check(!ups&&hangups==1,"and the one it replaced loses it");
	ipcbus_kproperty_set_peer_bus(property,ipcbus_kconn_id(next));
	name_counts(next,&ups,&hangups);
	check(!ups&&!hangups,"the same peer again says nothing");
	ipcbus_kproperty_set_peer_bus(property,0);
	name_counts(next,&ups,&hangups);
	check(!ups&&hangups==1,"a peer no more loses the name");
out:
	ipcbus_writer_fini(&w);
	if(later)ipcbus_ksub_destroy(later);
	if(next)ipcbus_kconn_destroy(next);
	if(watch)ipcbus_ksub_destroy(watch);
	if(property)ipcbus_kproperty_destroy(property);
	if(owner)ipcbus_kconn_destroy(owner);
	if(heir)ipcbus_kconn_destroy(heir);
	if(peer)ipcbus_kconn_destroy(peer);
}

#define BOUND_MANY (IPCBUS_LIST_MAX+8U)
#define BOUND_SHARE 128U

// pages through what conn is shown under path, returning the rows or -1
static int list_pages(ipcbus_kconn*conn,const char*path,unsigned*pages){
	static char at[IPCBUS_PATH_MAX+1],last[IPCBUS_NAME_MAX+1];
	int64_t kind=0;
	int rows=0;
	bool cursor=false;
	for(*pages=0;*pages<BOUND_MANY;){
		ipcbus_writer w;
		const void*data;
		size_t length;
		int r;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,path);
		if(cursor){
			ipcbus_write_key(&w,"cursor");ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"path");ipcbus_write_string(&w,at);
			ipcbus_write_key(&w,"name");ipcbus_write_string(&w,last);
			ipcbus_write_key(&w,"kind");ipcbus_write_int(&w,kind);
			ipcbus_write_map_end(&w);
		}
		ipcbus_write_map_end(&w);
		if(!(r=finish(&w,&data,&length)))r=call(conn,"/bus","ListPage",data,length,&length);
		ipcbus_writer_fini(&w);
		if(r)return -1;
		(*pages)++;
		ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
		ipcbus_view entries=ipcbus_view_get(root,"entries");
		ipcbus_view next=ipcbus_view_get(root,"next");
		rows+=(int)ipcbus_view_count(entries);
		if(ipcbus_view_is_null(next))return rows;
		const char*p=ipcbus_view_string(ipcbus_view_get(next,"path"),NULL);
		const char*n=ipcbus_view_string(ipcbus_view_get(next,"name"),NULL);
		if(!p||!n||!ipcbus_view_int(ipcbus_view_get(next,"kind"),&kind))return -1;
		strlcpy(at,p,sizeof(at));
		strlcpy(last,n,sizeof(last));
		cursor=true;
	}
	return -1;
}

// more names than a List may hold, nearly all of them another bus's
static __attribute__((noinline)) void bound_listing_test(void){
	static const char path[]="/kernel/tests/ipcbus-many";
	static const perm_cred admin={.role=AUX_ROLE_ADMIN,.caps=NS_CAP_FULL},plain={.caps=NS_CAP_FULL};
	static ipcbus_entry*found[IPCBUS_LIST_PAGE_MAX];
	ipcbus_kconn*owner=NULL,*outsider=NULL;
	ipcbus_kmethod**methods=calloc(BOUND_MANY,sizeof(*methods));
	const unsigned shared=(BOUND_MANY+BOUND_SHARE-1)/BOUND_SHARE;
	unsigned made=0,pages=0;
	size_t length,n;
	const void*data;
	ipcbus_writer w;
	bool more;
	ipcbus_writer_init(&w,NULL,0);
	if(!check(methods&&!ipcbus_kconn_create(0,&owner)&&!ipcbus_kconn_create(0,&outsider),
		"set up many bound names"))goto out;
	for(;made<BOUND_MANY;made++){
		char name[16];
		snprintf(name,sizeof(name),"m%05u",made);
		if(ipcbus_kmethod_create_mode_bus(path,name,0,0555,
			ipcbus_kconn_id(made%BOUND_SHARE?owner:outsider),late_bound_method,NULL,&methods[made]))break;
	}
	if(!check(made==BOUND_MANY,"register more names than a List may hold"))goto out;
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	check(!finish(&w,&data,&length)&&!call(outsider,"/bus","List",data,length,&length)&&
		ipcbus_view_count(ipcbus_view_root(reply,reply_len,NULL))==shared,
		"another bus's names do not count against a List");
	check(list_pages(outsider,path,&pages)==(int)shared&&pages>1,
		"ListPage leaves out none of a bus's own names across pages");
	{
		const ipcbus_kread read={.bus=ipcbus_kconn_id(outsider)+1000000};
		n=ipcbus_entry_page_visible(path,NULL,NULL,0,found,IPCBUS_LIST_PAGE_MAX,&more,&read,&plain);
		bool hidden=!n&&!more;
		while(n)ipcbus_entry_put(found[--n]);
		n=ipcbus_entry_page_visible(path,NULL,NULL,0,found,IPCBUS_LIST_PAGE_MAX,&more,&read,&admin);
		check(hidden&&n==IPCBUS_LIST_PAGE_MAX&&more,"full root is shown the names of any bus, root alone is not");
		while(n)ipcbus_entry_put(found[--n]);
	}
out:
	ipcbus_writer_fini(&w);
	while(made)ipcbus_kmethod_destroy(methods[--made]);
	free(methods);
	if(owner)ipcbus_kconn_destroy(owner);
	if(outsider)ipcbus_kconn_destroy(outsider);
}

static int ipcbus_hid_selftest(void){
	input_id id={.bustype=BUS_USB,.vendor=0x1234,.product=0x5678,.version=1};
	hid_device*hid=NULL,*second=NULL;
	ipcbus_kconn*conn=NULL,*other=NULL,*changed_conn=NULL;
	ipcbus_ksub*subscription=NULL,*changed=NULL;
	static char path[128],session[160],path2[128],session2[160];
	uint64_t instance=0,instance2=0;
	ipcbus_view value;
	int64_t number;
	unsigned mode;
	passed=failed=0;
	hid=hid_allocate_device(NULL,&id,"HID ipcbus model","selftest/hid",
		&fake_transport,NULL);
	if(!check(hid,"allocate the synthetic HID device"))goto out;
	if(!check(!hid_add_device(hid,descriptor,sizeof(descriptor)),
	   "register the synthetic HID device"))goto out;
	if(!check(!hid_ipcbus_path(hid,path,sizeof(path)),
	   "the HID device has a canonical object path"))goto out;
	check(!lookup_method("/kernel/hid","ListPage",0,NS_CAP_FULL)&&
		!lookup_method("/kernel/hid","ListPage",0,0)&&
		!lookup_method("/kernel/hid","ListPage",1000,0),
		"HID collection ListPage lookup is available to public callers");
	check(hid->hidraw,"hidraw shares the HID device queue");
	check(hidraw_nodes_private(), "hidraw nodes reject unprivileged access");
	check(hid->numbered[HID_INPUT_REPORT],
		"the descriptor declares numbered reports");
	check(!list_mode(path,"Info",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0444,
		"Info is public metadata");
	check(!list_mode(path,"ReportDescriptor",IPCBUS_OBJ_PROPERTY,&mode)&&
		mode==0400,"ReportDescriptor is restricted raw I/O");
	check(!list_mode(path,"ReportInfo",IPCBUS_OBJ_PROPERTY,&mode)&&
		mode==0444,"ReportInfo is public metadata");
	check(!list_mode(path,"Changed",IPCBUS_OBJ_CHANNEL,&mode)&&
		mode==0400,"Changed is restricted to the device owner");
	check(!list_mode(path,"Open",IPCBUS_OBJ_METHOD,&mode)&&mode==0600,
		"Open requires raw I/O authority");
	check(!list_mode(path,"Snapshot",IPCBUS_OBJ_METHOD,&mode)&&mode==0500,
		"Snapshot is restricted to the device owner");
	check(!lookup_method(path,"Snapshot",0,NS_CAP_FULL)&&
		!lookup_method(path,"Snapshot",0,0)&&
		lookup_method(path,"Snapshot",1000,0)==EACCES,
		"uid 1000 cannot look up Snapshot ReportDescriptor");
	check(!lookup_method(path,"Open",0,NS_CAP_FULL)&&
		lookup_method(path,"Open",0,0)==EACCES&&
		lookup_method(path,"Open",1000,0)==EACCES,
		"full IPC owner can look up the owner-only Open method");
	check(!get(path,"Info",&value)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL),
			"HID ipcbus model")&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"phys"),NULL),
			"selftest/hid")&&
		ipcbus_view_is_null(ipcbus_view_get(value,"unique"))&&
		ipcbus_view_int(ipcbus_view_get(value,"vendor"),&number)&&
		number==0x1234,"Info reports the HID transport identity");
	check(!get(path,"Instance",&value)&&ipcbus_view_int(value,&number)&&
		number>0,"Instance is a positive boot-local allocation");
	check(!get(path,"Generation",&value)&&ipcbus_view_int(value,&number)&&
		number>0,"Generation starts positive");
	check(!get(path,"Capabilities",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"schema_version"),&number)&&
		number==1,"Capabilities advertises the schema");
	{
		const uint8_t*blob;
		size_t length=0;
		check(!get(path,"ReportDescriptor",&value)&&
			(blob=ipcbus_view_blob(value,&length))&&
			length==sizeof(descriptor)&&!memcmp(blob,descriptor,length),
			"ReportDescriptor returns the parsed descriptor bytes");
		check(!get(path,"ReportDescriptorInfo",&value)&&
			ipcbus_view_int(ipcbus_view_get(value,"length_bytes"),&number)&&
			(size_t)number==sizeof(descriptor)&&
			ipcbus_view_int(ipcbus_view_get(value,"max_direct_bytes"),&number)&&
			number==IPCBUS_PROPERTY_MAX,"descriptor size is described");
		check(!get(path,"ReportInfo",&value)&&
			ipcbus_view_int(ipcbus_view_get(value,"count"),&number)&&
			number==3,"ReportInfo counts input, output and feature reports");
	}
	conn=new_conn();
	if(!check(conn,"create the HID bus connection"))goto out;
	if(!check(!snapshot(conn,path,"ReportInfo",&value)&&
	   report_row(value,1,"input",2)&&report_row(value,2,"output",2)&&
	   report_row(value,3,"feature",9),
	   "Snapshot describes every report ID, type and length"))goto out;
	{
		const uint8_t*blob;
		size_t length=0;
		check(!snapshot(conn,path,"ReportDescriptor",&value)&&
			(blob=ipcbus_view_blob(value,&length))&&
			length==sizeof(descriptor)&&!memcmp(blob,descriptor,length),
			"Snapshot returns the same descriptor bytes");
	}
	late_binding_watch_test();
	peer_binding_watch_test();
	bound_listing_test();
	ipcbus_kconn*outsider=new_conn();
	ipcbus_ksub*outside=NULL;
	check(outsider&&!ipcbus_kconn_subscribe_ex(outsider,"/kernel/hid",NULL,IPCBUS_REG_NAMES,0,&outside),
		"watch HID names as another bus");
	check(!open_session(conn,path,session,sizeof(session),&instance),
		"Open creates a private HID session");
	if(outsider){
		unsigned ups,hangups;
		name_counts(outsider,&ups,&hangups);
		check(ups&&ups==hangups,"another bus is told a late-bound HID session is gone");
	}
	if(outside)ipcbus_ksub_destroy(outside);
	if(outsider)ipcbus_kconn_destroy(outsider);
	check(!list_mode(session,"State",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0400,
		"session State is owner-only");
	check(!list_mode(session,"Events",IPCBUS_OBJ_CHANNEL,&mode)&&mode==0400,
		"session Events is owner-only");
	check(!list_mode(session,"Write",IPCBUS_OBJ_METHOD,&mode)&&mode==0700,
		"session Write requires output authority");
	check(!ipcbus_kconn_subscribe(conn,session,"Events",1,&subscription),
		"subscribe to private HID reports");
	changed_conn=new_conn();
	if(!check(changed_conn,"create the notification connection"))goto out;
	check(!ipcbus_kconn_subscribe(changed_conn,path,"Changed",2,&changed),
		"subscribe to HID object changes");
	{
		static uint8_t output[32];
		size_t length=0;
		check(!get_report(conn,session,"input",1,2,output,&length)&&
			length==2&&output[0]==1&&output[1]==0x41,
			"GetReport returns the transport's input report");
		check(get_report(conn,session,"input",1,1,output,&length)==EINVAL,
			"a report length that disagrees with the descriptor is refused");
		check(get_report(conn,session,"input",9,2,output,&length)==EINVAL,
			"an unknown report ID is refused");
		check(get_report(conn,session,"vendor",1,2,output,&length)==EINVAL,
			"an unknown report type is refused");
	}
	{
		static uint8_t feature[9]={3,1,2,3,4,5,6,7,8};
		size_t written=0;
		check(!set_report(conn,session,"feature",3,feature,sizeof(feature),
			&written)&&written==sizeof(feature)&&fake_writes==1&&
			fake_last_type==HID_FEATURE_REPORT&&fake_last_id==3&&
			fake_last_length==sizeof(feature)&&
			!memcmp(fake_last_data,feature,sizeof(feature)),
			"SetReport sends the validated feature report once");
		static uint8_t malformed[2]={3,0};
		check(set_report(conn,session,"feature",3,malformed,sizeof(malformed),
			&written)==EINVAL,
			"a malformed feature report is refused before transport");
	}
	{
		static uint8_t output_report[2]={2,0x7f};
		size_t written=0;
		check(!write_report(conn,session,output_report,sizeof(output_report),
			&written)&&written==2&&fake_writes==2&&
			fake_last_type==HID_OUTPUT_REPORT&&fake_last_id==2&&
			!memcmp(fake_last_data,output_report,sizeof(output_report)),
			"Write sends the output report through the same transaction");
		static uint8_t missing[2]={9,0};
		check(write_report(conn,session,missing,sizeof(missing),&written)==
			EINVAL,"Write refuses an unknown output report ID");
	}
	{
		static uint8_t report[2]={1,0x55};
		static hid_event_row event;
		int64_t generation=0;
		check(!hid_input_report(hid,report,sizeof(report)),
			"deliver a numbered input report through HID core");
		check(!recv_event(conn,&event)&&event.sequence>0&&
			event.report_id==1&&event.length==sizeof(report)&&
			!memcmp(event.data,report,sizeof(report)),
			"the private session receives the numbered report");
		check(!recv_generation(changed_conn,&generation)&&
			generation>0,"the object publishes a generation change");
	}
	other=new_conn();
	if(!check(other,"create a second bus connection"))goto out;
	{
		static uint8_t output[8];
		size_t length=0;
		int r=get_report(other,session,"input",1,2,output,&length);
		check(r==EACCES||r==ENOENT,
			"another bus cannot use the private HID session");
	}
	check(!close_session(conn,session,instance)&&
		!close_session(conn,session,instance),
		"Close is idempotent for the owning bus");
	{
		static uint8_t output[8];
		size_t length=0;
		int r=get_report(conn,session,"input",1,2,output,&length);
		check(r==ENOENT||r==ESTALE,
			"a closed session rejects further operations");
	}
	check(class_descriptor_matches(descriptor,sizeof(descriptor)),
		"the Linux hidraw device report_descriptor alias remains");
	check(bus_descriptor_matches(descriptor,sizeof(descriptor)),
		"the Linux HID device report_descriptor view remains");
	hid_destroy_device(hid);
	hid=NULL;
	check(get(path,"Info",&value)==ENOENT,
		"device removal withdraws the HID object");
	{
		static uint8_t output[8];
		size_t length=0;
		int r=get_report(conn,session,"input",1,2,output,&length);
		check(r==ENOENT||r==ESTALE,"device removal closes the HID session");
	}
	{
		input_id second_id={.bustype=BUS_USB,.vendor=0x0abc,
			.product=0x0def,.version=1};
		second=hid_allocate_device(NULL,&second_id,"HID input-only model",
			"selftest/hid-input",&fake_transport,NULL);
		if(!check(second,"allocate the input-only HID device"))goto out;
		if(!check(!hid_add_device(second,input_only_descriptor,
		   sizeof(input_only_descriptor)),"register the input-only device"))
			goto out;
		if(!check(!hid_ipcbus_path(second,path2,sizeof(path2)),
		   "the input-only device has an object"))goto out;
		if(!check(!open_session(conn,path2,session2,sizeof(session2),
		   &instance2),"open an input-only HID session"))goto out;
	}
	{
		static uint8_t output[8];
		size_t length=0,written=0;
		check(get_report(conn,session2,"feature",1,2,output,&length)==
			EOPNOTSUPP,"an absent report type is refused explicitly");
		static uint8_t report[2]={0,0};
		check(write_report(conn,session2,report,sizeof(report),&written)==
			EOPNOTSUPP,"a device without output reports refuses Write");
	}
	check(!close_session(conn,session2,instance2),
		"close the input-only session");
	{
		char behavior_session[160];
		uint64_t behavior_instance;
		if(check(!open_session(conn,path2,behavior_session,
			sizeof(behavior_session),&behavior_instance),
			"reopen an input session for the kiosk production-path test"))
			kiosk_hid_behavior_test(conn,second,behavior_session);
	}
	hid_destroy_device(second);
	second=NULL;
	check(get(path2,"Info",&value)==ENOENT,
		"removing the input-only device withdraws its object");
out:
	if(hid)hid_destroy_device(hid);
	if(second)hid_destroy_device(second);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(changed)ipcbus_ksub_destroy(changed);
	if(changed_conn)ipcbus_kconn_destroy(changed_conn);
	if(other)ipcbus_kconn_destroy(other);
	if(conn)ipcbus_kconn_destroy(conn);
	log_info("IPCBUS HID self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_hid_objects,"ipcbus-hid",
	"IPCBUS HID report objects and sessions",
	ipcbus_hid_selftest,SELFTEST_DEFAULT);
