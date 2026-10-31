/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<cJSON.h>
#include"../dnsd/dnsd.h"
#include"tests.h"

static cJSON*record(const char*name,const char*type,const char*key,
	const char*value,const char*source,uint64_t until){
	cJSON*item=cJSON_CreateObject(),*data=cJSON_CreateObject();
	if(!item||!data){
		cJSON_Delete(item);cJSON_Delete(data);
		return NULL;
	}
	cJSON_AddStringToObject(item,"name",name);
	cJSON_AddStringToObject(item,"type",type);
	cJSON_AddNumberToObject(item,"ttl",30);
	cJSON_AddStringToObject(item,"source",source);
	cJSON_AddStringToObject(data,key,value);
	cJSON_AddItemToObject(item,"data",data);
	if(until)cJSON_AddNumberToObject(item,"valid_until_ms",(double)until);
	return item;
}

int test_dns_bus(void){
	static dnsd d;
	static dns_local_record records[8];
	size_t count=0;
	bool zone=false;
	uint64_t now=net_now_ms();
	static uint8_t buffer[8192];
	ipcbus_writer w;
	const void*data;
	size_t length;
	struct test_result r={0};
	memset(&d,0,sizeof(d));
	d.local=cJSON_CreateArray();
	d.hosts=cJSON_CreateArray();
	cJSON_AddItemToArray(d.local,record("dup.test","A","address",
		"192.0.2.1","static",0));
	cJSON_AddItemToArray(d.hosts,record("dup.test","A","address",
		"192.0.2.2","hosts",0));
	cJSON_AddItemToArray(d.local,record("dup.test","A","address",
		"192.0.2.3","dhcp",0));
	test_check(&r,dnsd_local_lookup(&d,"dup.test",DNS_TYPE_A,records,8,&count,
		&zone,now)==0&&count==3&&!strcmp(records[0].source,"static")&&
		!strcmp(records[1].source,"hosts")&&!strcmp(records[2].source,"dhcp"),
		"order static, hosts and DHCP local records");
	cJSON_AddItemToArray(d.local,record("gone.test","A","address",
		"192.0.2.4","dhcp",now-1));
	test_check(&r,dnsd_local_lookup(&d,"gone.test",DNS_TYPE_A,records,8,&count,
		&zone,now)==ENOENT,"drop expired DHCP local records");
	cJSON_Delete(d.local);
	d.local=cJSON_CreateArray();
	ipcbus_writer_init(&w,buffer,sizeof(buffer));
	ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"record");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,"bus.test");
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"A");
	ipcbus_write_key(&w,"ttl");ipcbus_write_int(&w,40);
	ipcbus_write_key(&w,"data");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_string(&w,"192.0.2.9");
	ipcbus_write_map_end(&w);ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"source");ipcbus_write_string(&w,"dhcp");
	ipcbus_write_key(&w,"link");ipcbus_write_string(&w,"l1_1");
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	test_check(&r,ipcbus_writer_finish(&w,&data,&length)==0&&
		dnsd_local_set(&d,ipcbus_view_root(data,length,NULL),now)==0&&
		dnsd_local_lookup(&d,"bus.test",DNS_TYPE_A,records,8,&count,&zone,
		now)==0&&count==1&&!strcmp(records[0].source,"dhcp"),
		"replace DHCP local records from a bus value");
	test_check(&r,dnsd_local_add_json(&d,record("bad..name","A","address",
		"192.0.2.1","dhcp",0),"dhcp",NULL,0)==EINVAL,
		"reject invalid local record names");
	return (int)r.failed;
}
