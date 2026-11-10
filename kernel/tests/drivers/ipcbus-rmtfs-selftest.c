/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-rmtfs-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include"../../drivers/soc/qcom/rmtfs-mem.h"

static unsigned passed,failed;
static uint64_t reply[16384];
static size_t reply_len;
static uint8_t request_data[8192]__attribute__((aligned(8)));
static uint8_t property_value[8192];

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

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static ipcbus_kconn*new_conn(void){
	ipcbus_kconn*conn=NULL;
	return ipcbus_kconn_create(0,&conn)?NULL:conn;
}

static int open_region(ipcbus_kconn*conn,const char*path,char*out,
	size_t size,uint64_t*instance){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int64_t number;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"Open",data,length,&length)))return r;
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	const char*created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	if(!created||strlen(created)>=size)return ENAMETOOLONG;
	if(!ipcbus_view_int(ipcbus_view_get(root,"instance"),&number)||number<=0)
		return EBADMSG;
	strcpy(out,created);
	if(instance)*instance=(uint64_t)number;
	return 0;
}

static int read_region(ipcbus_kconn*conn,const char*path,uint32_t offset,
	uint32_t length,const void**blob,size_t*blob_len){
	ipcbus_writer w;
	const void*data;
	size_t value_len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,offset);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,length);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&value_len)))return r;
	if((r=call(conn,path,"Read",data,value_len,&value_len)))return r;
	*blob=ipcbus_view_blob(ipcbus_view_root(reply,reply_len,NULL),blob_len);
	return *blob?0:EBADMSG;
}

static int write_region(ipcbus_kconn*conn,const char*path,uint32_t offset,
	const void*blob,size_t blob_len,size_t*completed){
	ipcbus_writer w;
	const void*data;
	size_t value_len;
	int64_t number;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,offset);
	ipcbus_write_key(&w,"data");ipcbus_write_blob(&w,blob,blob_len);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&value_len)))return r;
	if((r=call(conn,path,"Write",data,value_len,&value_len)))return r;
	if(!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,
	   NULL),"completed"),&number))return EBADMSG;
	if(completed)*completed=(size_t)number;
	return 0;
}

static int map_region(ipcbus_kconn*conn,const char*path,uint32_t offset,
	uint32_t length,bool writable){
	ipcbus_writer w;
	const void*data;
	size_t value_len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"offset_bytes");ipcbus_write_int(&w,offset);
	ipcbus_write_key(&w,"length");ipcbus_write_int(&w,length);
	ipcbus_write_key(&w,"writable");ipcbus_write_bool(&w,writable);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&value_len)))return r;
	return call(conn,path,"Map",data,value_len,&value_len);
}

static int rmtfs_selftest(void){
	static device dev;
	static qcom_rmtfs_mem mem;
	uint8_t*sram=NULL;
	ipcbus_kconn*conn=NULL,*other=NULL;
	ipcbus_ksub*subscription=NULL;
	char path[192],session[256],second[256];
	uint64_t session_instance=0,second_instance=0;
	ipcbus_view value;
	const void*blob=NULL;
	size_t blob_len=0,completed=0;
	uint8_t pattern[16];
	int64_t number;
	bool boolean;
	int cleanup=0;
	passed=failed=0;
	spinlock_init(&dev.lock);
	spinlock_init(&dev.tx_lock);
	strcpy(dev.id,"rmtfs-test");
	dev.status=DEVICE_STARTED;
	if(!(sram=zalloc(4096)))return ENOMEM;
	for(size_t i=0;i<4096;i++)sram[i]=(uint8_t)(i*3U);
	memzero(&mem,sizeof(mem));
	spinlock_init(&mem.lock);
	mem.dev=&dev;
	mem.base=sram;
	mem.size=4096;
	mem.client_id=7;
	mem.ready=true;
	if(!check(!rmtfs_ipcbus_register(&mem),
	   "publish the synthetic RMTFS region"))goto out;
	cleanup=1;
	if(!check(!kobject_bus_path(path,sizeof(path),"/kernel/soc/rmtfs",
	   dev.id),"the region has a canonical path"))goto out;
	conn=new_conn();
	other=new_conn();
	if(!check(conn&&other,"create two bus connections"))goto out;
	if(!check(!get(path,"Info",&value),"read RMTFS Info"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"size_bytes"),&number)&&
		number==4096,"Info reports the region size");
	check(ipcbus_view_int(ipcbus_view_get(value,"client_id"),&number)&&
		number==7,"Info reports the client id");
	check(ipcbus_view_bool(ipcbus_view_get(value,"secure"),&boolean)&&
		!boolean,"an unassigned region is not secure");
	if(!check(!get(path,"State",&value),"read RMTFS State"))goto out;
	check(ipcbus_view_bool(ipcbus_view_get(value,"assigned"),&boolean)&&
		!boolean,"an unassigned region reports assigned false");
	if(!check(!open_region(conn,path,session,sizeof(session),
	   &session_instance),"open the RMTFS session"))goto out;
	if(!check(!ipcbus_kconn_subscribe(conn,session,"Events",0,
	   &subscription),"subscribe to region events"))goto out;
	for(size_t i=0;i<sizeof(pattern);i++)pattern[i]=(uint8_t)(0xa0U+i);
	check(!write_region(conn,session,32,pattern,sizeof(pattern),&completed)&&
		completed==sizeof(pattern)&&!memcmp(sram+32,pattern,sizeof(pattern)),
		"Write copies bytes into the region");
	check(!read_region(conn,session,32,sizeof(pattern),&blob,&blob_len)&&
		blob_len==sizeof(pattern)&&!memcmp(blob,pattern,sizeof(pattern)),
		"Read returns the same bytes");
	check(read_region(conn,session,4090,16,&blob,&blob_len)==ERANGE,
		"Read rejects a range past the region");
	check(write_region(conn,session,4090,pattern,sizeof(pattern),NULL)==ERANGE,
		"Write rejects a range past the region");
	check(map_region(conn,session,0,16,false)==EOPNOTSUPP,
		"Map is withheld until mappings are revocable");
	check(open_region(conn,path,second,sizeof(second),NULL)==EBUSY,
		"one region has one owner session");
	check(read_region(other,session,0,1,&blob,&blob_len)==EACCES,
		"another bus cannot read the private session");
	spinlock_lock(&mem.lock);
	mem.assignment_active=true;
	spinlock_unlock(&mem.lock);
	check(read_region(conn,session,0,1,&blob,&blob_len)==EACCES,
		"assigned memory refuses reads");
	check(write_region(conn,session,0,pattern,1,NULL)==EACCES,
		"assigned memory refuses writes");
	check(!get(path,"Info",&value)&&
		ipcbus_view_bool(ipcbus_view_get(value,"secure"),&boolean)&&
		boolean,"assigned memory reports secure");
	check(!get(path,"State",&value)&&
		ipcbus_view_bool(ipcbus_view_get(value,"assigned"),&boolean)&&
		boolean,"assigned memory reports assigned");
	spinlock_lock(&mem.lock);
	mem.assignment_active=false;
	spinlock_unlock(&mem.lock);
	{
		ipcbus_writer w;
		const void*data;
		size_t length;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"instance");
		ipcbus_write_int(&w,session_instance);
		ipcbus_write_map_end(&w);
		check(!finish(&w,&data,&length)&&
			!call(conn,session,"Close",data,length,&length),
			"Close ends the region session");
	}
	{
		struct ipcbus_recv_ent ent;
		size_t got=0;
		for(unsigned attempt=0;attempt<4;attempt++){
			if(selftest_wait_recv(conn,NULL,0,&ent,1,&got)||!got)
				continue;
			if(ent.type!=IPCBUS_MSG_EVENT){
				if(ent.off!=IPCBUS_OFF_NONE){
					uint32_t handle=ent.handle;
					(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,
						0,&got);
				}
				continue;
			}
			ipcbus_view root=ipcbus_kconn_value(conn,&ent);
			check(!strcmp(ipcbus_view_string(ipcbus_view_get(root,
				"kind"),NULL),"peer-offline"),
				"closing the session reports peer offline");
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,
					&got);
			}
			break;
		}
	}
	rmtfs_ipcbus_unregister(&mem);
	cleanup=0;
	check(get(path,"Info",&value)==ENOENT,
		"removal withdraws the region object");
	check(read_region(conn,session,0,1,&blob,&blob_len)==ENOENT,
		"removal revokes the region session");
	check(!rmtfs_ipcbus_register(&mem),"the region can be published again");
	cleanup=1;
	check(!open_region(conn,path,second,sizeof(second),&second_instance),
		"the republished region opens a session");
	rmtfs_ipcbus_unregister(&mem);
	cleanup=0;
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(other)ipcbus_kconn_destroy(other);
	if(conn)ipcbus_kconn_destroy(conn);
	if(cleanup)rmtfs_ipcbus_unregister(&mem);
	free(sram);
	log_info("IPCBUS RMTFS self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_rmtfs_regions,"ipcbus-rmtfs",
	"IPCBUS RMTFS region objects and firmware sessions",
	rmtfs_selftest,SELFTEST_DEFAULT);
