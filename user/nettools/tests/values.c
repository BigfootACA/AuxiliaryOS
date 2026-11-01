/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fcntl.h>
#include<limits.h>
#include<stdlib.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>
#include"../shared/network.h"
#include"tests.h"

static int test_bus_json(void){
	ipcbus_writer w;
	ipcbus_value*value=NULL;
	ipcbus_view root;
	const void*data;
	size_t length;
	cJSON*json=NULL;
	struct test_result r={0};
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"big");ipcbus_write_int(&w,3000000000LL);
	ipcbus_write_key(&w,"blob");
	ipcbus_write_blob(&w,"\x01\xab",2);
	ipcbus_write_key(&w,"array");ipcbus_write_array_begin(&w);
	ipcbus_write_string(&w,"one");ipcbus_write_bool(&w,true);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	test_check(&r,!ipcbus_writer_finish(&w,&data,&length),
		"finish a structured value");
	root=ipcbus_view_root(data,length,NULL);
	test_check(&r,!net_bus_to_json(root,&json),"decode a structured value");
	test_check(&r,net_json_i64(json,"big",0,0,INT64_MAX)==3000000000LL,
		"preserve integers above INT_MAX");
	cJSON_AddNumberToObject(json,"above",9223372036854775808.0);
	test_check(&r,net_json_i64(json,"above",-1,-1,INT64_MAX)==-1,
		"reject a number rounded to the signed integer boundary");
	cJSON_AddNumberToObject(json,"fraction",1.5);
	test_check(&r,net_json_i64(json,"fraction",-1,-1,INT64_MAX)==-1,
		"reject a fractional integer field");
	test_check(&r,net_json_int(json,"big",-1,0,INT_MAX)==-1,
		"reject an integer above the requested range");
	cJSON_AddNumberToObject(json,"small_fraction",3.5);
	test_check(&r,net_json_int(json,"small_fraction",-1,0,INT_MAX)==-1,
		"reject a fractional integer field");
	test_check(&r,!strcmp(net_json_string(json,"blob",""),"01ab"),
		"encode binary data as lowercase hex");
	test_check(&r,net_json_bool(json,"missing",true),
		"use the requested boolean fallback");
	test_check(&r,cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(
		json,"array"))==2,"round-trip nested arrays");
	cJSON_Delete(json);
	json=cJSON_CreateObject();
	cJSON_AddNumberToObject(json,"big",3000000000.0);
	cJSON_AddStringToObject(json,"text","value");
	test_check(&r,!net_json_to_bus(json,&value),"encode JSON as a bus value");
	ipcbus_value_free(value);
	cJSON_Delete(json);
	ipcbus_writer_fini(&w);
	return (int)r.failed;
}

static int test_string_lists(void){
	static const char*const allowed[]={"one","two"};
	ipcbus_writer w;
	const void*data;
	size_t length;
	netd_strings strings={0};
	struct test_result r={0};
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"one");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"two");ipcbus_write_int(&w,2);
	ipcbus_write_map_end(&w);
	ipcbus_writer_finish(&w,&data,&length);
	test_check(&r,net_view_key_allowed(ipcbus_view_root(data,length,NULL),
		allowed,2),"accept every allowed map key");
	ipcbus_writer_fini(&w);

	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	ipcbus_write_string(&w,"alpha");
	ipcbus_write_string(&w,"beta");
	ipcbus_write_array_end(&w);
	ipcbus_writer_finish(&w,&data,&length);
	test_check(&r,net_string_array(ipcbus_view_root(data,length,NULL),
		&strings)&&strings.count==2&&!strcmp(strings.items[1],"beta"),
		"copy string arrays");
	net_strings_free(&strings);
	ipcbus_writer_fini(&w);
	return (int)r.failed;
}

static int test_numbers(void){
	struct test_result r={0};
	struct timespec wall,monotonic;
	char*end=NULL;
	double first=strtod("  -12.5e1tail",&end);
	test_check(&r,first==-125.0&&end&&!strcmp(end,"tail"),
		"parse a signed decimal exponent without long double");
	double second=strtod("0.125",&end);
	test_check(&r,second==0.125,"parse a decimal fraction without long double");
	test_check(&r,!clock_gettime(CLOCK_REALTIME,&wall)&&wall.tv_nsec>=0&&
		wall.tv_nsec<1000000000L,"read the realtime clock without an RTC");
	test_check(&r,!clock_gettime(CLOCK_MONOTONIC,&monotonic)&&
		monotonic.tv_nsec>=0&&monotonic.tv_nsec<1000000000L,
		"read the monotonic clock");
	return (int)r.failed;
}

static int test_files(void){
	char directory[128],path[160],link[160],text[32];
	uint8_t mac[6];
	size_t length;
	struct stat st;
	struct test_result r={0};
	snprintf(directory,sizeof(directory),"/tmp/nettools-test-%ld",(long)getpid());
	snprintf(path,sizeof(path),"%s/value",directory);
	snprintf(link,sizeof(link),"%s/link",directory);
	test_check(&r,!mkdir(directory,0700),"create a test directory");
	test_check(&r,!net_write_atomic(path,"first",5,0600)&&
		!stat(path,&st)&&(st.st_mode&0777)==0600,
		"write an owned atomic file");
	test_check(&r,!net_write_atomic(path,"second",6,0600)&&
		!net_read_regular(path,text,sizeof(text),&length)&&length==6&&
		!memcmp(text,"second",6),"atomically replace file contents");
	test_check(&r,!symlink(path,link)&&net_read_regular(link,text,
		sizeof(text),&length)<0&&errno==ELOOP,
		"never follow a symlink when reading configuration");
	test_check(&r,!net_parse_hardware("02:00:00:12:34:56",mac,sizeof(mac))&&
		mac[0]==2&&mac[5]==0x56,"parse a permanent hardware address");
	test_check(&r,net_parse_hardware("02:00:00:12:34",mac,sizeof(mac))==EINVAL&&
		net_parse_hardware("02:00:00:12:34:zz",mac,sizeof(mac))==EINVAL,
		"reject truncated and non-hex hardware addresses");
	test_check(&r,!strcmp(net_error_name(-ESTALE),"Stale"),
		"map negative errno values to public error names");
	unlink(link);
	unlink(path);
	rmdir(directory);
	return (int)r.failed;
}

int test_values(void){
	int failed=0;
	failed+=test_bus_json();
	failed+=test_string_lists();
	failed+=test_files();
	failed+=test_numbers();
	printf("nettools values test: %s\n",failed?"failed":"passed");
	return failed;
}
