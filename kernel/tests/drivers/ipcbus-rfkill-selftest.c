/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-rfkill-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/radio/rfkill.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>

static unsigned passed,failed;
static uint8_t property_value[8192];
static uint8_t request_data[256];
static uint64_t reply_data[1024];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int write_bool(const char*path,const char*name,bool value){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_bool(&w,value);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r&&length<=sizeof(request_data)){
		memcpy(request_data,data,length);
		data=request_data;
	}
	if(!r)r=ipcbus_kproperty_write(path,name,data,length,0,NULL);
	ipcbus_writer_fini(&w);
	return r;
}

static int read_text(const char*path,char*text,size_t size,size_t*done){
	file*file=NULL;
	int r=file_open(NULL,&file,path,FILE_READ);
	if(r)return r;
	r=file_read(file,text,size-1,done);
	file_unref(file);
	if(!r)text[*done]=0;
	return r;
}

static int write_text(const char*path,const char*text){
	file*file=NULL;
	size_t done=0;
	int r=file_open(NULL,&file,path,FILE_WRITE);
	if(!r)r=file_write(file,text,strlen(text),&done);
	if(file)file_unref(file);
	return r;
}

struct mock_radio{
	bool blocked;
	unsigned calls;
};

static int mock_block(rfkill*rfk,bool blocked){
	struct mock_radio*mock=rfk->private;
	mock->blocked=blocked;
	mock->calls++;
	return 0;
}

static const rfkill_ops mock_ops={.set_block=mock_block};

static int recv_changed(ipcbus_kconn*conn,bool want_soft,bool want_hard,
	bool want_blocked){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<8;attempt++){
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
		bool soft,hard,blocked;
		int64_t sequence,monotonic;
		r=ipcbus_view_int(ipcbus_view_get(view,"sequence"),&sequence)&&
			sequence>0&&ipcbus_view_int(ipcbus_view_get(view,
			"monotonic_ns"),&monotonic)&&monotonic>=0&&
			ipcbus_view_bool(ipcbus_view_get(view,"soft"),&soft)&&
			ipcbus_view_bool(ipcbus_view_get(view,"hard"),&hard)&&
			ipcbus_view_bool(ipcbus_view_get(view,"blocked"),&blocked)?
			0:EBADMSG;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		if(r)return r;
		if(soft==want_soft&&hard==want_hard&&blocked==want_blocked)return 0;
	}
	return EAGAIN;
}

static bool page_has(ipcbus_kconn*conn,const char*path){
	ipcbus_view page,entries;
	size_t length=0;
	int status=0,r;
	bool found=false;
	r=selftest_wait_call(conn,"/kernel/radio/rfkill","ListPage",NULL,0,
		reply_data,sizeof(reply_data),&length,&status,0);
	if(r||status){
		log_error("ListPage failed: r=%d status=%d",r,status);
		return false;
	}
	page=ipcbus_view_root(reply_data,length,NULL);
	entries=ipcbus_view_get(page,"entries");
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		const char*entry=ipcbus_view_string(ipcbus_view_get(
			ipcbus_view_at(entries,i),"path"),NULL);
		if(entry&&!strcmp(entry,path))found=true;
	}
	if(!found)log_error("ListPage lacks %s (%zu entries)",path,
		ipcbus_view_count(entries));
	return found;
}

static int rfkill_selftest(void){
	struct mock_radio mock={0};
	device dev={0};
	rfkill rfk={
		.name="ipcbus-rfkill-test",.dev=&dev,.type=RFKILL_TYPE_BLUETOOTH,
		.ops=&mock_ops,.private=&mock,
	};
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value;
	char base[128],path[160],sysfs[128],text[32];
	size_t done=0;
	int64_t number;
	bool flag,soft,hard,blocked;
	unsigned calls;
	passed=failed=0;
	strlcpy(dev.id,"ipcbus-rfkill-test",sizeof(dev.id));
	if(!check(!rfkill_register(&rfk),"register a synthetic rfkill"))goto out;
	if(kobject_bus_path(base,sizeof(base),"/kernel/radio/rfkill",dev.id)){
		check(false,"format the rfkill object path");
		goto out;
	}
	snprintf(path,sizeof(path),"%s/radio0",base);
	check(mock.calls==1&&!mock.blocked,"registration applies the initial state");
	if(!check(!get(path,"Info",&value),"read rfkill Info"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_MAP,"Info is a map");
	check(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL),
		"ipcbus-rfkill-test"),"Info reports the radio name");
	check(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL),
		"bluetooth"),"Info reports the Linux radio type");
	if(!check(!get(path,"Index",&value),"read rfkill Index"))goto out;
	check(ipcbus_view_int(value,&number)&&number>0&&
		number==(int64_t)rfk.id,"Index reports the provider radio id");
	if(!check(!get(path,"SoftBlocked",&value),"read SoftBlocked"))goto out;
	check(ipcbus_view_bool(value,&flag)&&!flag,"SoftBlocked starts clear");
	if(!check(!get(path,"HardBlocked",&value),"read HardBlocked"))goto out;
	check(ipcbus_view_bool(value,&flag)&&!flag,"HardBlocked starts clear");
	if(!check(!get(path,"Blocked",&value),"read Blocked"))goto out;
	check(ipcbus_view_bool(value,&flag)&&!flag,"Blocked starts clear");
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&subscription),
		"subscribe to rfkill changes");
	calls=mock.calls;
	check(!write_bool(path,"SoftBlocked",true),
		"SoftBlocked accepts a reviewed software block");
	check(mock.blocked&&mock.calls==calls+1,
		"a software block calls the provider callback");
	check(!recv_changed(conn,true,false,true),
		"a software block publishes the typed Changed map");
	check(!rfkill_get_soft_blocked(&rfk,&soft)&&soft&&
		!rfkill_get_hard_blocked(&rfk,&hard)&&!hard&&
		!rfkill_get_blocked(&rfk,&blocked)&&blocked,
		"the core getters report the software block");
	check(!rfkill_set_hard_blocked(&rfk,true),
		"the platform can assert a hard block");
	check(mock.blocked&&!recv_changed(conn,true,true,true),
		"a hard block adds hard state and publishes it");
	check(!write_bool(path,"SoftBlocked",false),
		"SoftBlocked accepts clearing the software block");
	check(mock.blocked,"clearing soft state cannot clear a hard block");
	check(!rfkill_get_soft_blocked(&rfk,&soft)&&!soft&&
		!rfkill_get_hard_blocked(&rfk,&hard)&&hard&&
		!rfkill_get_blocked(&rfk,&blocked)&&blocked,
		"Blocked remains the OR of soft and hard");
	check(!recv_changed(conn,false,true,true),
		"clearing soft state keeps the hard state in Changed");
	check(!rfkill_set_hard_blocked(&rfk,false),
		"the platform can release a hard block");
	check(!mock.blocked&&!recv_changed(conn,false,false,false),
		"releasing the hard block unblocks the radio");
	snprintf(sysfs,sizeof(sysfs),"/sys/class/rfkill/rfkill%u/soft",rfk.sysfs_index);
	if(!check(!read_text(sysfs,text,sizeof(text),&done),
	   "read the sysfs soft view"))goto out;
	check(strtol(text,NULL,10)==0,"sysfs soft matches the bus state");
	snprintf(sysfs,sizeof(sysfs),"/sys/class/rfkill/rfkill%u/hard",rfk.sysfs_index);
	if(!check(!read_text(sysfs,text,sizeof(text),&done),
	   "read the sysfs hard view"))goto out;
	check(strtol(text,NULL,10)==0,"sysfs hard matches the bus state");
	snprintf(sysfs,sizeof(sysfs),"/sys/class/rfkill/rfkill%u/soft",rfk.sysfs_index);
	check(!write_text(sysfs,"1\n"),"the sysfs soft view accepts a block");
	check(mock.blocked,"the sysfs soft write calls the provider");
	if(!check(!get(path,"SoftBlocked",&value),"reread SoftBlocked"))goto out;
	check(ipcbus_view_bool(value,&flag)&&flag,
		"an ipcbus SoftBlocked write reaches the same state");
	snprintf(sysfs,sizeof(sysfs),"/sys/class/rfkill/rfkill%u/hard",rfk.sysfs_index);
	check(write_text(sysfs,"1\n")!=0,
		"the sysfs hard view rejects software writes");
	check(!rfkill_get_hard_blocked(&rfk,&hard)&&!hard,
		"a rejected sysfs hard write changes nothing");
	check(write_bool(path,"HardBlocked",true)!=0,
		"the ipcbus hard property rejects user writes");
	check(page_has(conn,path),"ListPage publishes the radio object");
	check(!rfkill_unregister(&rfk),"unregister the synthetic rfkill");
	check(get(path,"Info",&value)==ENOENT,
		"unregistering withdraws the radio object");
	check(read_text(sysfs,text,sizeof(text),&done)!=0,
		"unregistering removes the sysfs view");
	check(rfkill_set_hard_blocked(&rfk,true)==ENODEV,
		"a withdrawn radio rejects hard state changes");
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	if(rfk.registered)(void)rfkill_unregister(&rfk);
	log_info("IPCBUS rfkill self test done: %u passed, %u failed",passed,
		failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_rfkill_state,"ipcbus-rfkill",
	"IPCBUS per-radio rfkill state and views",rfkill_selftest,
	SELFTEST_DEFAULT);
