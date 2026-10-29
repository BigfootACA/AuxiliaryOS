/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Console endpoints as a client sees them: opening one, attaching more
 * clients, the bounded rings in both directions, and end of file. */

#define TAG "virt-console-test"
#include<kernel/virt/bus.h>
#include<kernel/virt/console.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<aux/ipcbus-virt.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

static unsigned passed,failed;
static uint64_t request_words[32];
static uint64_t reply_words[64];
static size_t last_reply_len;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static ipcbus_view reply_view(void){
	return ipcbus_view_root(reply_words,last_reply_len,NULL);
}

static int call(ipcbus_kconn*conn,const char*path,const char*name,
	int64_t version,int failure){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0,r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,version);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call(conn,path,name,data,len,reply_words,
		sizeof(reply_words),&last_reply_len,&status,2000);
	ipcbus_writer_fini(&w);
	if(r)return r;
	return status?status:failure;
}

/* Open an endpoint and keep its stream and path. */
static int open_console(ipcbus_kconn*conn,file**stream,char*path,size_t cap,
	uint64_t*id){
	ipcbus_writer w;
	ipcbus_khandle handles[1];
	const void*data;
	size_t len,count=0;
	int status=0,r;
	memset(handles,0,sizeof(handles));
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(conn,VIRT_BUS_ROOT,"ConsoleOpen",data,
		len,NULL,0,reply_words,sizeof(reply_words),&last_reply_len,&status,
		2000,handles,ARRAY_SIZE(handles),&count);
	ipcbus_writer_fini(&w);
	if(r)return r;
	if(status)return status;
	const char*value=ipcbus_view_string(ipcbus_view_get(reply_view(),"path"),
		NULL);
	if(!value||count!=1||!handles[0].file){
		if(handles[0].file)file_unref(handles[0].file);
		return EINVAL;
	}
	strlcpy(path,value,cap);
	if(id){
		const char*base=strrchr(value,'/');
		*id=strtoull(base?base+1:value,NULL,16);
	}
	*stream=handles[0].file;
	return 0;
}

static int attach(ipcbus_kconn*conn,const char*path,file**stream){
	ipcbus_writer w;
	ipcbus_khandle handles[1];
	const void*data;
	size_t len,count=0;
	int status=0,r;
	memset(handles,0,sizeof(handles));
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(conn,path,"Attach",data,len,NULL,0,
		reply_words,sizeof(reply_words),&last_reply_len,&status,2000,
		handles,ARRAY_SIZE(handles),&count);
	ipcbus_writer_fini(&w);
	if(r)return r;
	if(status)return status;
	if(count!=1||!handles[0].file)return EINVAL;
	*stream=handles[0].file;
	return 0;
}

static int stop_console(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0,r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call(conn,path,"Stop",data,len,reply_words,
		sizeof(reply_words),&last_reply_len,&status,2000);
	ipcbus_writer_fini(&w);
	return r?:status;
}

static int64_t reply_int(const char*key){
	int64_t value=0;
	if(!ipcbus_view_int(ipcbus_view_get(reply_view(),key),&value))return -1;
	return value;
}

static void validation_test(ipcbus_kconn*conn){
	int r;
	r=call(conn,VIRT_BUS_ROOT,"ConsoleOpen",2,0);
	check(r==-ENOTSUP,"ConsoleOpen rejects another protocol version");
	r=call(conn,VIRT_BUS_ROOT,"ConsoleOpen",1,0);
	check(r==0,"ConsoleOpen accepts version 1");
	r=ipcbus_kconn_call(conn,VIRT_BUS_ROOT,"ConsoleOpen",NULL,0,reply_words,
		sizeof(reply_words),&last_reply_len,NULL,2000);
	check(r!=0,"ConsoleOpen refuses an empty request");
}

static void streaming_test(ipcbus_kconn*conn){
	file*first=NULL,*second=NULL;
	virt_console*console=NULL;
	char path[64]={0};
	char buffer[64];
	uint64_t id=0;
	size_t writes=0,reads=0;
	if(!check(!open_console(conn,&first,path,sizeof(path),&id),
		"ConsoleOpen answers a stream and a path"))goto out;
	check(!strncmp(path,VIRT_BUS_ROOT "/console/",
		strlen(VIRT_BUS_ROOT)+9),"the endpoint lives under the virt tree");
	if(!check((console=virt_console_lookup(id))!=NULL,
		"the endpoint is found by its id"))goto out;
	if(!check(!file_write(first,"hello",5,&writes)&&writes==5,
		"a client writes to the endpoint"))goto out;
	check(!virt_console_read(console,buffer,sizeof(buffer),&reads,false,100)&&
		reads==5&&!memcmp(buffer,"hello",5),
		"the model reads exactly those bytes");
	check(!virt_console_write(console,"guest",5,&writes)&&writes==5,
		"the model writes to the stream");
	check(!file_read(first,buffer,sizeof(buffer),&reads)&&reads==5&&
		!memcmp(buffer,"guest",5),"the client reads the guest output");
	if(check(!attach(conn,path,&second),
		"Attach gives another client its own stream")){
		check(reply_int("epoch")>=0,"Attach answers the epoch");
		check(!virt_console_write(console,"both",4,&writes)&&writes==4,
			"the model writes once to every attachment");
		check(!file_read(first,buffer,sizeof(buffer),&reads)&&reads==4&&
			!memcmp(buffer,"both",4),"the first client gets it");
		check(!file_read(second,buffer,sizeof(buffer),&reads)&&reads==4&&
			!memcmp(buffer,"both",4),"the second client gets it too");
		file_unref(second);
		second=NULL;
		virt_bus_test_flush();
	}
	/* Bounded output: a client that never reads never blocks the model. */
	{
		static uint8_t big[VIRT_CONSOLE_OUTPUT_SIZE*2];
		size_t got=0;
		memset(big,'b',sizeof(big));
		check(!virt_console_write(console,big,sizeof(big),&writes)&&
			writes==sizeof(big),"a large guest write is accepted");
		check(!file_read(first,buffer,sizeof(buffer),&got)&&
			got<sizeof(big),"the slow client keeps a bounded amount");
		check(!virt_console_ended(console),
			"dropping output does not end the endpoint");
	}
	/* Bounded input: a client cannot make the kernel buffer grow. */
	{
		static uint8_t big[VIRT_CONSOLE_INPUT_SIZE*2];
		size_t put=0,drain=0;
		memset(big,'i',sizeof(big));
		first->flags|=FILE_NONBLOCK;
		check(!file_write(first,big,sizeof(big),&put)&&
			put==VIRT_CONSOLE_INPUT_SIZE,
			"a nonblocking client fills the bounded input ring");
		check(file_write(first,big,sizeof(big),&put)==EAGAIN&&!put,
			"and the next write is refused rather than growing it");
		check(!virt_console_read(console,big,VIRT_CONSOLE_INPUT_SIZE,&drain,
			false,100)&&drain==VIRT_CONSOLE_INPUT_SIZE,
			"the model drains the whole bounded ring");
	}
	/* The last attachment closing retires the endpoint. */
	if(console){
		virt_console_put(console);
		console=NULL;
	}
	file_unref(first);
	first=NULL;
	virt_bus_test_flush();
	check(virt_console_lookup(id)==NULL,"the retired endpoint is gone");
	check(ipcbus_kproperty_get(path,"State",reply_words,
		sizeof(reply_words),&last_reply_len,NULL)==ENOENT,
		"its properties are unpublished");
	return;
	out:
	if(console)virt_console_put(console);
	if(second)file_unref(second);
	if(first)file_unref(first);
	virt_bus_test_flush();
}

static void stop_test(ipcbus_kconn*conn){
	file*stream=NULL;
	virt_console*console=NULL;
	char path[64]={0};
	char buffer[16];
	uint64_t id=0;
	size_t writes=0,reads=0;
	const char*state;
	ipcbus_view counters;
	if(!check(!open_console(conn,&stream,path,sizeof(path),&id),
		"open a second endpoint"))return;
	if(!check((console=virt_console_lookup(id))!=NULL,
		"find the second endpoint"))goto out;
	check(!stop_console(conn,path),"Stop ends the endpoint");
	check(!ipcbus_kproperty_get(path,"State",reply_words,
		sizeof(reply_words),&last_reply_len,NULL),
		"the state is readable after Stop");
	state=ipcbus_view_string(reply_view(),NULL);
	check(state&&!strcmp(state,"stopped"),"the state says stopped");
	check(!file_read(stream,buffer,sizeof(buffer),&reads)&&!reads,
		"the client sees end of file");
	check(!virt_console_read(console,buffer,sizeof(buffer),&reads,false,100)&&
		!reads,"the model sees end of file");
	check(virt_console_ended(console),"the endpoint reports it ended");
	check(file_write(stream,"x",1,&writes)==EPIPE&&!writes,
		"a write to a stopped endpoint is refused");
	check(attach(conn,path,&stream)==-ENODEV,
		"Attach after Stop is refused");
	check(!ipcbus_kproperty_get(path,"Counters",reply_words,
		sizeof(reply_words),&last_reply_len,NULL),
		"the counters stay readable");
	counters=reply_view();
	int64_t attachments=-1;
	check(ipcbus_view_int(ipcbus_view_get(counters,"attachments"),
		&attachments)&&attachments==1,
		"the counters report one attachment");
	out:
	if(console)virt_console_put(console);
	if(stream)file_unref(stream);
	virt_bus_test_flush();
}

static int console_selftest(void){
	ipcbus_kconn*conn=NULL;
	size_t len=0;
	int prepared;
	/* Run standalone: nothing else has prepared the platform root. */
	prepared=ipcbus_kproperty_get(VIRT_BUS_ROOT,"Version",reply_words,
		sizeof(reply_words),&len,NULL);
	if(prepared)return prepared;
	if(!check(!ipcbus_kconn_create(64*1024,&conn),"create a kernel connection"))
		return ENOMEM;
	validation_test(conn);
	streaming_test(conn);
	stop_test(conn);
	ipcbus_kconn_destroy(conn);
	virt_bus_test_flush();
	log_info("virt console self test done: %u passed, %u failed",passed,failed);
	return failed?1:0;
}

REGISTER_DRIVER_SELFTEST(virt_console,"virt-console",
	"console endpoints, attachments, bounded rings and end of file",
	console_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
