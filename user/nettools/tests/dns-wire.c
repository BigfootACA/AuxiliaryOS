/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<cJSON.h>
#include"../dnsd/dnsd.h"
#include"tests.h"

static uint16_t read_u16(const uint8_t*p){
	return (uint16_t)((uint16_t)p[0]<<8|p[1]);
}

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
	packet[0]=3;packet[1]='a';packet[2]='b';packet[3]='c';
	packet[4]=0xc0;packet[5]=10;packet[6]=0;
	test_check(&r,dns_wire_name(packet,7,0,name,sizeof(name),&next)==EBADMSG,
		"reject a pointer that jumps forward");
	packet[4]=0xc0;packet[5]=0;
	test_check(&r,dns_wire_name(packet,6,0,name,sizeof(name),&next)==EBADMSG,
		"reject a pointer that aliases the name it belongs to");
	packet[0]=0xc0;packet[1]=2;packet[2]=0xc0;packet[3]=0;
	test_check(&r,dns_wire_name(packet,4,0,name,sizeof(name),&next)==EBADMSG,
		"reject two pointers that lead nowhere");
	return (int)r.failed;
}

static int test_record_bounds(void){
	uint8_t packet[512];
	dns_rr records[4];
	size_t count=1;
	struct test_result r={0};
	/* one question for the root, then one A answer for it */
	memset(packet,0,sizeof(packet));
	packet[7]=1;                       /* ANCOUNT=1 */
	packet[5]=1;                       /* QDCOUNT=1 */
	packet[12]=0;                      /* question name: root */
	packet[13]=0;packet[14]=1;         /* type A */
	packet[15]=0;packet[16]=1;         /* class IN */
	packet[17]=0;                      /* answer name: root */
	packet[18]=0;packet[19]=1;         /* type A */
	packet[20]=0;packet[21]=1;         /* class IN */
	packet[22]=0;packet[23]=0;packet[24]=0;packet[25]=60;
	packet[26]=0;packet[27]=4;         /* RDLENGTH */
	packet[28]=192;packet[29]=0;packet[30]=2;packet[31]=7;
	test_check(&r,dns_wire_records(packet,32,records,4,&count)==0&&
		count==1&&records[0].type==DNS_TYPE_A&&records[0].length==4,
		"parse an answer that ends at the last byte");
	packet[5]=2;
	test_check(&r,dns_wire_records(packet,32,records,4,&count)==EBADMSG,
		"reject a question count the packet does not hold");
	packet[5]=1;packet[26]=0xff;packet[27]=0xff;
	test_check(&r,dns_wire_records(packet,32,records,4,&count)==EBADMSG,
		"reject an RDLENGTH past the packet");
	packet[26]=0;packet[27]=4;
	packet[6]=0xff;packet[7]=0xff;
	test_check(&r,dns_wire_records(packet,32,records,4,&count)==ENOSPC,
		"bound the record count before reading any of them");
	packet[6]=0;packet[7]=0;
	{
		/* an SOA whose rname is a pointer to its owner name */
		static const uint8_t soa[]={1,'b',0,0xc0,0x0c,0,0,0,0,0,0,0,0,0,
			0,0,0,0,0,0,0,0,0,0,0};
		memset(packet,0,sizeof(packet));
		packet[2]=0x80;
		packet[7]=1;
		packet[12]=1;packet[13]='a';packet[14]=0;
		packet[15]=0;packet[16]=6;         /* type SOA */
		packet[17]=0;packet[18]=1;         /* class IN */
		packet[19]=0;packet[20]=0;packet[21]=0;packet[22]=60;
		packet[23]=0;packet[24]=(uint8_t)sizeof(soa);
		memcpy(packet+25,soa,sizeof(soa));
		test_check(&r,dns_wire_records(packet,25+sizeof(soa),records,4,
			&count)==0&&count==1&&records[0].type==DNS_TYPE_SOA,
			"resolve an SOA name through a pointer to its owner");
		packet[24]=(uint8_t)(sizeof(soa)-1);
		test_check(&r,dns_wire_records(packet,24+sizeof(soa),records,4,
			&count)==EBADMSG,"reject an SOA one byte short of its fields");
	}
	return (int)r.failed;
}

static int test_tcp_bounds(void){
	static uint8_t frame[4+DNSD_PACKET_MAX];
	size_t used=0;
	struct test_result r={0};
	memset(frame,0,sizeof(frame));
	frame[0]=0xff;frame[1]=0xff;
	test_check(&r,dns_wire_tcp_frame(frame,sizeof(frame),DNSD_PACKET_MAX,
		&used)==EBADMSG,"reject a 65535-byte TCP DNS prefix");
	frame[0]=(uint8_t)((DNSD_PACKET_MAX+1)>>8);
	frame[1]=(uint8_t)(DNSD_PACKET_MAX+1);
	test_check(&r,dns_wire_tcp_frame(frame,sizeof(frame),DNSD_PACKET_MAX,
		&used)==EBADMSG,"reject a TCP DNS prefix past the packet bound");
	frame[0]=(uint8_t)(DNSD_PACKET_MAX>>8);
	frame[1]=(uint8_t)DNSD_PACKET_MAX;
	test_check(&r,dns_wire_tcp_frame(frame,2,DNSD_PACKET_MAX,
		&used)==EAGAIN,"wait for the rest of a bounded TCP frame");
	frame[2]=0x12;
	test_check(&r,dns_wire_tcp_frame(frame,3,DNSD_PACKET_MAX,&used)==EAGAIN,
		"wait across a partial TCP read");
	frame[DNSD_PACKET_MAX+1]=0x34;
	test_check(&r,dns_wire_tcp_frame(frame,DNSD_PACKET_MAX+2,
		DNSD_PACKET_MAX,&used)==0&&used==DNSD_PACKET_MAX+2,
		"accept one complete frame at the exact bound");
	frame[0]=0;frame[1]=0;
	test_check(&r,dns_wire_tcp_frame(frame,2,DNSD_PACKET_MAX,&used)==EBADMSG,
		"reject a zero-length TCP DNS frame");
	return (int)r.failed;
}

static int test_negative_soa(void){
	uint8_t packet[128];
	uint32_t ttl=0;
	bool negative=false;
	size_t at=12;
	struct test_result r={0};
	memset(packet,0,sizeof(packet));
	packet[2]=0x81;packet[3]=0x83;
	packet[5]=1;packet[9]=1;
	packet[at++]=1;packet[at++]='a';
	packet[at++]=4;memcpy(packet+at,"test",4);at+=4;
	packet[at++]=0;
	packet[at++]=0;packet[at++]=6;
	packet[at++]=0;packet[at++]=1;
	packet[at++]=0xc0;packet[at++]=0x0c;
	packet[at++]=0;packet[at++]=6;
	packet[at++]=0;packet[at++]=1;
	packet[at++]=0;packet[at++]=0;packet[at++]=0;packet[at++]=60;
	packet[at++]=0;packet[at++]=24;
	packet[at++]=0xc0;packet[at++]=0x0c;
	packet[at++]=0xc0;packet[at++]=0x0c;
	memset(packet+at,0,20);at+=20;
	packet[at-4]=0;packet[at-3]=0;packet[at-2]=0;packet[at-1]=30;
	test_check(&r,dns_wire_ttl(packet,at,&negative,&ttl)==0&&negative&&
		ttl==30,"read a negative TTL through a compressed SOA");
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

static int test_truncate(void){
	uint8_t packet[1024];
	size_t length=0,out_length=0x1234;
	struct test_result r={0};
	memset(packet,0,sizeof(packet));
	test_check(&r,dns_wire_query("large.test",DNS_TYPE_A,DNS_CLASS_IN,
		0x4321,packet,sizeof(packet),&length)==0&&length<512,
		"build a DNS response question");
	for(size_t at=length;at<600;at++)packet[at]=at&0xff;
	length=600;
	packet[2]=0x81;packet[3]=0x80;packet[5]=1;
	packet[6]=0;packet[7]=1;
	test_check(&r,dns_wire_truncate(packet,length,512,&out_length)==0&&
		out_length==28&&(packet[2]&2)&&
		read_u16(packet+4)==1&&read_u16(packet+6)==0&&
		read_u16(packet+8)==0&&read_u16(packet+10)==0,
		"truncate an oversized response to its question with TC");
	test_check(&r,dns_wire_truncate(packet,10,512,&out_length)==EBADMSG,
		"reject truncation of a response without a complete question");
	return (int)r.failed;
}

int test_dns_wire(void){
	return test_name_limits()+test_pointer_loop()+test_tcp_bounds()+
		test_answer_parse()+test_record_bounds()+test_negative_soa()+
		test_truncate();
}
