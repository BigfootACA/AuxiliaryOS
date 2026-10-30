/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "kconf-real-test"
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/boot.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kconf.h>
#include<kernel/task/task-api.h>

static int update(ipcbus_kconn*conn,const char*method,bool tree,int value){
	uint64_t request[64],reply[16];
	ipcbus_writer w;
	const void*data;
	size_t size,len;
	int r,status;
	ipcbus_writer_init(&w,request,sizeof(request));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");
	ipcbus_write_string(&w,tree?"/tests/kconf":"/tests/kconf/value");
	if(strcmp(method,"Delete")){
		ipcbus_write_key(&w,"tree");ipcbus_write_bool(&w,tree);
		ipcbus_write_key(&w,"value");
		if(tree){ipcbus_write_map_begin(&w);ipcbus_write_key(&w,"value");}
		ipcbus_write_int(&w,value);
		if(tree)ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&size)))return r;
	r=ipcbus_kconn_call(conn,KCONF_PATH,method,data,size,reply,sizeof(reply),&len,&status,1000);
	return r?:status<0?-status:0;
}

static void kconf_real_selftest(void){
	kconf_watch_t*watch=NULL;
	ipcbus_kconn*conn=NULL;
	uint64_t buf[32];
	size_t len;
	int64_t value;
	unsigned passed=0,failed=0;
	int r;
	if(cmdline_lookup("kconf_real_test")<0)return;
	if((r=ipcbus_kconn_create(0,&conn))||
		(r=kconf_watch("/tests/kconf/value",5000,&watch))){
		log_error("FAIL: real config service unavailable: %s",strerror(r));
		failed++;goto out;
	}
	for(unsigned i=0;i<2;i++){
		r=update(conn,"Set",i!=0,42+(int)i);
		if(!r)r=kconf_wait(watch,buf,sizeof(buf),&len,1000);
		if(!r&&ipcbus_view_int(ipcbus_view_root(buf,len,NULL),&value)&&value==42+(int)i)passed++;
		else{log_error("FAIL: real config %s: %s",i?"ancestor replacement":"set",strerror(r));failed++;}
	}
	r=update(conn,"Delete",true,0);
	if(!r&&kconf_wait(watch,buf,sizeof(buf),&len,1000)==ENOENT&&!len&&!buf[0])passed++;
	else{log_error("FAIL: real config ancestor deletion");failed++;}
	out:
	kconf_unwatch(watch);
	if(conn)ipcbus_kconn_destroy(conn);
	log_info("kconf real self test done: %u passed, %u failed",passed,failed);
}
/* The configuration daemon is a userspace service which only starts once
 * the kernel reports the completed boot, so a probe-init test would wait
 * for an event that cannot happen yet. */
static int kconf_real_task(void*arg){
	(void)arg;
	while(!kernel_boot_completed())task_msleep(10);
	kconf_real_selftest();
	return 0;
}

static void kconf_real_start(void){
	task*worker;
	if(cmdline_lookup("kconf_real_test")<0)return;
	if(!(worker=task_create_kernel_ex("kconf-real",kconf_real_task,NULL,
		TASK_PRIORITY_DEFAULT,true))||task_start(worker))
		log_error("cannot start the real configuration self test");
}
REGISTER_PROBE_INIT(kconf_real_start);
