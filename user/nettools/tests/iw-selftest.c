/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* iw's scan against a netd radio the test plays, whose scan ends before Scan answers. */
#include<ipcbus.h>

static int fake_read_property(int bus,const char*path,const char*name,ipcbus_result*result);
static int fake_call_method(int bus,const char*path,const char*name,const ipcbus_value*args,
	ipcbus_result*result);
static int fake_call_method_writer(int bus,const char*path,const char*name,ipcbus_writer*w,
	ipcbus_result*result);
static int fake_subscribe(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*data);
static int fake_close(int handle);
static void fake_result_release(int bus,ipcbus_result*result);
#define ipcbus_read_property fake_read_property
#define ipcbus_call_method fake_call_method
#define ipcbus_call_method_writer fake_call_method_writer
#define ipcbus_subscribe fake_subscribe
#define ipcbus_close fake_close
#define ipcbus_result_release fake_result_release
#include"../iw.c"
#undef ipcbus_read_property
#undef ipcbus_call_method
#undef ipcbus_call_method_writer
#undef ipcbus_subscribe
#undef ipcbus_close
#undef ipcbus_result_release

#define RADIO NETD_BUS_PATH "/Wifi/wphy0"
#define FAKE_SUBSCRIPTION 0x7ffffff0
#define FAKE_RESULT 0x80000000U

static unsigned checks,failures;
static bool scanned;
static char scan_path[96],results_path[96];

static void check(bool ok,const char*message){
	checks++;
	if(ok)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int fake_answer(ipcbus_writer*w,ipcbus_result*result){
	const void*data=NULL;
	size_t length=0;
	void*copy;
	if(ipcbus_writer_finish(w,&data,&length)||!(copy=malloc(length?length:1))){
		ipcbus_writer_fini(w);
		errno=ENOMEM;
		return -1;
	}
	memcpy(copy,data,length);
	ipcbus_writer_fini(w);
	memset(result,0,sizeof(*result));
	result->value=ipcbus_view_root(copy,length,NULL);
	result->flags=FAKE_RESULT;
	return 0;
}

static int fake_read_property(int bus,const char*path,const char*name,ipcbus_result*result){
	ipcbus_writer w;
	(void)bus;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(!strcmp(path,NETD_BUS_PATH "/Wifi")&&!strcmp(name,"Items")){
		ipcbus_write_key(&w,"Items");ipcbus_write_array_begin(&w);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"id");ipcbus_write_string(&w,"wphy0");
		ipcbus_write_map_end(&w);
		ipcbus_write_array_end(&w);
	}else if(!strcmp(path,RADIO)&&!strcmp(name,"State")){
		/* Once Scan ran, its scan has already finished: the event came before the cookie. */
		ipcbus_write_key(&w,"ifname");ipcbus_write_string(&w,"wlan0");
		ipcbus_write_key(&w,"scan_cookie");ipcbus_write_int(&w,scanned?7:6);
		ipcbus_write_key(&w,"scanning");ipcbus_write_bool(&w,false);
		ipcbus_write_key(&w,"last_error");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"code");ipcbus_write_int(&w,0);
		ipcbus_write_map_end(&w);
	}else{
		ipcbus_writer_fini(&w);
		errno=ENOENT;
		return -1;
	}
	ipcbus_write_map_end(&w);
	return fake_answer(&w,result);
}

static int fake_call_method_writer(int bus,const char*path,const char*name,ipcbus_writer*args,
	ipcbus_result*result){
	ipcbus_writer w;
	(void)bus;
	(void)args;
	if(strcmp(name,"Scan")){
		errno=ENOENT;
		return -1;
	}
	strlcpy(scan_path,path,sizeof(scan_path));
	scanned=true;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"scan_cookie");ipcbus_write_int(&w,7);
	ipcbus_write_map_end(&w);
	return fake_answer(&w,result);
}

static int fake_call_method(int bus,const char*path,const char*name,const ipcbus_value*args,
	ipcbus_result*result){
	(void)bus;
	(void)args;
	(void)result;
	if(!strcmp(name,"ScanResults"))strlcpy(results_path,path,sizeof(results_path));
	errno=ENODATA;
	return -1;
}

static int fake_subscribe(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*data){
	(void)bus,(void)path,(void)name,(void)cb,(void)data;
	return FAKE_SUBSCRIPTION;
}

static int fake_close(int handle){
	return handle==FAKE_SUBSCRIPTION?0:ipcbus_close(handle);
}

static void fake_result_release(int bus,ipcbus_result*result){
	if(result->flags==FAKE_RESULT){
		free((void*)result->value.at);
		memset(result,0,sizeof(*result));
		return;
	}
	ipcbus_result_release(bus,result);
}

int main(void){
	int bus=ipcbus_create();
	uint64_t start=net_now_ms();
	int r=bus>=0?iw_scan(bus,"wlan0",NULL):EBADF;
	uint64_t elapsed=net_now_ms()-start;
	check(r==ENODATA&&elapsed<IW_SCAN_TIMEOUT_MS/2,
		"a scan that finished before its cookie arrived is not waited out");
	check(!strcmp(scan_path,RADIO)&&!strcmp(results_path,RADIO),
		"Scan and ScanResults go to the radio the interface belongs to");
	if(bus>=0)ipcbus_destroy(bus);
	printf("iw selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
