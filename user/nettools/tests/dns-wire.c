/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<cJSON.h>
#include"../dnsd/dnsd.h"
#include"tests.h"

static int test_name_limits(void){
	char label[65],name[300];
	uint8_t out[512];
	size_t length=0;
	struct test_result r={0};
	memset(label,'a',64);label[64]=0;
	test_check(&r,dns_wire_encode_name(label,out,sizeof(out),&length)==EINVAL,
		"reject a 64-byte DNS label");
	label[63]=0;
	test_check(&r,dns_wire_encode_name(label,out,sizeof(out),&length)==0&&
		length==65,"accept a 63-byte DNS label");
	snprintf(name,sizeof(name),"%s.%s.%s.%s",label,label,label,label);
	test_check(&r,dns_wire_encode_name(name,out,sizeof(out),&length)==EINVAL,
		"reject a name longer than 255 bytes");
	return (int)r.failed;
}

static int test_pointer_loop(void){
	uint8_t packet[16]={0xc0,0x00};
	char name[256];
	struct test_result r={0};
	size_t next=0;
	test_check(&r,dns_wire_name(packet,sizeof(packet),0,name,sizeof(name),
		&next)==EBADMSG,"reject a compression pointer loop");
	test_check(&r,dns_wire_name(packet,1,1,name,sizeof(name),&next)==EINVAL,
		"reject a name outside the packet");
	return (int)r.failed;
}

static int test_answer_parse(void){
	uint8_t query[512],answer[1024];
	dns_local_record record;
	dns_question question;
	dns_rr records[4];
	cJSON data;
	size_t query_length=0,answer_length=0,count=0;
	uint32_t ttl=0;
	bool negative=true;
	struct test_result r={0};
	memset(&data,0,sizeof(data));
	data.type=cJSON_Object;
	cJSON_AddStringToObject(&data,"address","192.0.2.7");
	record=(dns_local_record){.name="Host.Test",.type=DNS_TYPE_A,
		.class_=DNS_CLASS_IN,.ttl=60,.data=&data,.source="static"};
	test_check(&r,dns_wire_query("host.test",DNS_TYPE_A,DNS_CLASS_IN,
		0x1234,query,sizeof(query),&query_length)==0&&query_length>12,
		"encode a DNS query");
	test_check(&r,dns_wire_answer(query,query_length,&record,1,0,answer,
		sizeof(answer),&answer_length)==0&&answer_length>query_length,
		"encode a DNS answer");
	test_check(&r,dns_wire_response(query,query_length,answer,answer_length,
		&question)==0&&!strcmp(question.name,"host.test"),
		"match a response question case-insensitively");
	test_check(&r,dns_wire_records(answer,answer_length,records,4,&count)==0&&
		count==1&&records[0].type==DNS_TYPE_A&&records[0].length==4,
		"parse a bounded resource record");
	test_check(&r,dns_wire_ttl(answer,answer_length,&negative,&ttl)==0&&
		!negative&&ttl==60,"read a positive TTL");
	test_check(&r,dns_wire_records(answer,answer_length-1,records,4,&count)!=0,
		"reject a truncated RDLENGTH");
	record.ttl=0;
	test_check(&r,dns_wire_answer(query,query_length,&record,1,0,answer,
		sizeof(answer),&answer_length)==0&&
		dns_wire_ttl(answer,answer_length,&negative,&ttl)==-ENODATA&&ttl==0,
		"report a zero TTL as uncacheable");
	return (int)r.failed;
}

int test_dns_wire(void){
	return test_name_limits()+test_pointer_loop()+test_answer_parse();
}
