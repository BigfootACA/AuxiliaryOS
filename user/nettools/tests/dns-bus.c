/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<stdlib.h>
#include<net/if.h>
#include<poll.h>
#include<sys/ioctl.h>
#include<unistd.h>
#include<cJSON.h>
#include"../dnsd/dnsd.h"
#include"../netd/netd.h"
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

static void query_done(dnsd*d,dnsd_job*job,int result,void*data){
	int*answer=data;
	(void)d;(void)job;
	*answer=result;
}

struct query_done_info{
	unsigned calls;
	int result;
};

static void query_done_record(dnsd*d,dnsd_job*job,int result,void*data){
	struct query_done_info*info=data;
	(void)d;(void)job;
	info->calls++;
	info->result=result;
}

static const uint8_t negative_packet[]={
	0,1,0x81,0x83,0,1,0,0,0,1,0,0,
	3,'f','o','o',4,'t','e','s','t',0,0,1,0,1,
	0,0,6,0,1,0,0,0,30,0,22,
	0,0,
	0,0,0,1,0,0,0,1,0,0,0,1,
	0,0,0,1,0,0,0,30
};

static size_t negative_with_opt(uint8_t*packet,uint8_t extended_rcode){
	size_t length=sizeof(negative_packet);
	memcpy(packet,negative_packet,length);
	packet[10]=0;
	packet[11]=1;
	packet[length++]=0;
	packet[length++]=0;
	packet[length++]=DNS_TYPE_OPT;
	packet[length++]=0x04;
	packet[length++]=0xd0;
	packet[length++]=extended_rcode;
	packet[length++]=0;
	packet[length++]=0;
	packet[length++]=0;
	packet[length++]=0;
	packet[length++]=0;
	return length;
}

static int setup_negative_job(dnsd*d,dnsd_job**job,int*result,
	const uint8_t*packet,size_t length){
	memset(d,0,sizeof(*d));
	d->local=cJSON_CreateArray();
	d->hosts=cJSON_CreateArray();
	if(!d->local||!d->hosts)return 1;
	d->nlinks=1;
	strlcpy(d->links[0].id,"l1",sizeof(d->links[0].id));
	d->links[0].default_route=true;
	d->links[0].scope=1;
	d->links[0].nservers=1;
	d->links[0].servers[0].family=AF_INET;
	d->links[0].servers[0].port=53;
	d->attempts=1;
	d->jobs=calloc(DNSD_MAX_INFLIGHT,sizeof(*d->jobs));
	if(!d->jobs)return 1;
	*job=&d->jobs[0];
	(*job)->used=true;
	(*job)->d=d;
	(*job)->done=query_done;
	(*job)->user=result;
	(*job)->candidate=0;
	(*job)->ncandidates=2;
	(*job)->link.scope=1;
	strlcpy((*job)->candidates[0],"foo.test",DNSD_NAME_MAX);
	strlcpy((*job)->candidates[1],"foo.test.s1.test",DNSD_NAME_MAX);
	strlcpy((*job)->question.name,"foo.test",DNSD_NAME_MAX);
	(*job)->question.id=0x1234;
	(*job)->question.type=DNS_TYPE_A;
	(*job)->question.class_=DNS_CLASS_IN;
	(*job)->client_flags=0;
	(*job)->fd=-1;
	(*job)->reply_length=length;
	memcpy((*job)->reply,packet,length);
	return 0;
}

static void cleanup_negative_job(dnsd*d){
	dnsd_job_close_all(d);
	cJSON_Delete(d->local);
	cJSON_Delete(d->hosts);
}

extern int dnsd_test_configured_families(ipcbus_view value, bool *configured4,
					 bool *configured6);

static int bind_ipv4(const char*address,uint16_t port,int type,uint16_t*port_out);
static int loopback_alias(const char*address,bool add);

static int test_lease_copy(void);
static int test_configured_families(void);
static int test_final_negative_header(void);
static int test_nodata_no_advance(void);
static int test_cached_nodata_no_advance(void);
static int test_edns_rcode_no_advance(void);
static int test_edns_cached_rcode_no_advance(void);
static int test_nonblocking_query(void);
static int test_forwarded_answer(void);
static int test_tcp_frame_bounds(void);
static int test_spoofed_answers(void);
static int test_udp_limits(void);

static int test_query_slots(void){
	static dnsd d;
	dnsd_job*job;
	int result=0x55, r;
	struct test_result tests={0};
	const char *const expected[]={
		"foo.test",
		"foo.test.s11.test","foo.test.s12.test","foo.test.s13.test",
		"foo.test.s14.test","foo.test.s15.test","foo.test.s16.test",
	};
	memset(&d,0,sizeof(d));
	d.local=cJSON_CreateArray();
	d.hosts=cJSON_CreateArray();
	d.nlinks=2;
	d.ndots=1;
	for(size_t link=0;link<2;link++){
		char id[16],suffix[64];
		snprintf(id,sizeof(id),"link%zu",link+1);
		strlcpy(d.links[link].id,id,sizeof(d.links[link].id));
		d.links[link].scope=link+1;
		d.links[link].nsearch=6;
		for(size_t i=0;i<6;i++){
			snprintf(suffix,sizeof(suffix),"s%zu%zu.test",
				link+1,i+1);
			strlcpy(d.links[link].search[i],suffix,
				sizeof(d.links[link].search[i]));
		}
	}
	d.jobs=calloc(DNSD_MAX_INFLIGHT,sizeof(*d.jobs));
	test_check(&tests,d.jobs,"allocate query jobs for the candidate test");
	if(!d.jobs){cJSON_Delete(d.local);cJSON_Delete(d.hosts);return 1;}
	for(size_t link=0;link<2;link++)for(size_t i=0;i<6;i++){
		char name[80];
		snprintf(name,sizeof(name),"foo.test.s%zu%zu",link+1,i+1);
		cJSON_AddItemToArray(d.local,record(name,"A","address",
			"192.0.2.1","static",0));
	}
	r=dnsd_query_start(&d,&(dnsd_request){.name="foo.test",.type=DNS_TYPE_A,
		.class_=DNS_CLASS_IN,.uid=1000,.search=true},
		query_done,&result,NULL);
	job=&d.jobs[0];
	test_check(&tests,r==0&&result==0&&job->used==false,
		"answer the first bounded search candidate locally");
	test_check(&tests,job->ncandidates==ARRAY_SIZE(expected),
		"the bounded search candidate count is exact");
	for(size_t i=0;i<ARRAY_SIZE(expected);i++)
		test_check(&tests,!strcmp(job->candidates[i],expected[i]),
			"search candidates follow link and suffix order");
	test_check(&tests,d.inflight==0,"the local answer releases its uid slot");
	{
		static const uint8_t negative[] = {
			0, 1, 0x81, 0x83, 0, 1, 0, 0, 0, 1, 0, 0,
			3, 'f', 'o', 'o', 4, 't', 'e', 's', 't', 0, 0, 1, 0, 1,
			0, 0, 6, 0, 1, 0, 0, 0, 30, 0, 22,
			0, 0,
			0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1,
			0, 0, 0, 1, 0, 0, 0, 0
		};

		d.jobs[0].used = true;
		d.jobs[0].candidate = 0;
		d.jobs[0].ncandidates = ARRAY_SIZE(expected);
		d.jobs[0].fd = -1;
		d.jobs[0].reply_length = sizeof(negative);
		memcpy(d.jobs[0].reply, negative, sizeof(negative));
		dnsd_test_job_accept(&d.jobs[0], net_now_ms());
		test_check(&tests, result == 0 && d.jobs[0].candidate == 1 &&
			   !strcmp(d.jobs[0].question.name, expected[1]),
			   "advance from the first search candidate after NXDOMAIN");
		dnsd_job_close_all(&d);
	}
	dnsd_job_close_all(&d);
	cJSON_Delete(d.local);
	cJSON_Delete(d.hosts);
	free(d.jobs);
	return (int)tests.failed;
}

static int test_inflight_reuse(void){
	static dnsd d;
	static const char upstream_address[]="198.51.100.1";
	int result=0;
	int r;
	uint16_t port=0;
	int server=-1;
	dnsd_job*job=NULL;
	bool aliases_added=false;
	struct test_result tests={0};

	memset(&d,0,sizeof(d));
	d.local=cJSON_CreateArray();
	d.hosts=cJSON_CreateArray();
	d.nlinks=2;
	d.ndots=2;
	d.timeout_ms=100;
	d.attempts=2;
	for(size_t link=0;link<2;link++){
		d.links[link].scope=link+1;
		d.links[link].nservers=1;
		d.links[link].default_route=true;
	}
	if(loopback_alias(upstream_address,true)){
		test_check(&tests,0,"add the non-loopback server alias");
		goto out;
	}
	aliases_added=true;
	server=bind_ipv4(upstream_address,0,SOCK_DGRAM,&port);
	test_check(&tests,server>=0,"bind the forwarding server address");
	if(server<0)goto out;
	d.links[0].servers[0].family=AF_INET;
	d.links[0].servers[0].port=port;
	inet_pton(AF_INET,upstream_address,d.links[0].servers[0].address);
	for(size_t link=1;link<d.nlinks;link++){
		d.links[link].servers[0].family=AF_INET;
		d.links[link].servers[0].port=port;
		inet_pton(AF_INET,upstream_address,
			d.links[link].servers[0].address);
	}
	{
		dnsd_job *held_a, *held_b;
		result=0x55;
		r=dnsd_query_start(&d,&(dnsd_request){
			.name="pending.test",.type=DNS_TYPE_A,
			.class_=DNS_CLASS_IN,.uid=1000},
			query_done,&result,&held_a);
		test_check(&tests,r==0&&result==0x55&&held_a,
			"hold the first uid slot");
		result=0x55;
		r=dnsd_query_start(&d,&(dnsd_request){
			.name="pending.test",.type=DNS_TYPE_A,
			.class_=DNS_CLASS_IN,.uid=1001},
			query_done,&result,&held_b);
		test_check(&tests,r==0&&result==0x55&&held_b,
			"hold the second uid slot");
		if(held_a)dnsd_job_cancel(&d,held_a);
		for(size_t i=0;i<33;i++){
			result=0x55;
			r=dnsd_query_start(&d,&(dnsd_request){
				.name="pending.test",.type=DNS_TYPE_A,
				.class_=DNS_CLASS_IN,.uid=2000+i},
				query_done,&result,&job);
			test_check(&tests,r==0&&result==0x55&&job,
				"rotate uids through the released middle slot");
			if(job)dnsd_job_cancel(&d,job);
		}
		if(held_b)dnsd_job_cancel(&d,held_b);
	}
	{
		dnsd_job*jobs[48]={0};
		for(size_t i=0;i<48;i++){
			result=0x55;
			r=dnsd_query_start(&d,&(dnsd_request){
				.name="pending.test",.type=DNS_TYPE_A,
				.class_=DNS_CLASS_IN,.uid=1000+i},
				query_done,&result,&job);
			if(r==0&&job)jobs[i]=job;
		}
		for(size_t i=0;i<48;i++)if(jobs[i])dnsd_job_cancel(&d,jobs[i]);
		for(size_t i=0;i<48;i++)jobs[i]=NULL;
	}
	result=0x55;
	r=dnsd_query_start(&d,&(dnsd_request){
		.name="pending.test",.type=DNS_TYPE_A,
		.class_=DNS_CLASS_IN,.uid=1000},
		query_done,&result,&job);
	test_check(&tests,r==0&&result==0x55&&job,
		"a uid can be admitted after its slot was reused");
	dnsd_job_cancel(&d,job);
	job=NULL;
out:
	test_check(&tests,d.inflight==0&&d.nuid_inflight==0&&d.nsource_inflight==0,
		"interleaved uid queries release every in-flight slot");
	if(server>=0){
		dnsd_job *held_source_a, *held_source_b;
		uint8_t first[4]={198,51,100,1},second[4]={198,51,100,2};
		result=0x55;
		r=dnsd_query_start(&d,&(dnsd_request){
			.name="missing.test",.type=DNS_TYPE_A,
			.class_=DNS_CLASS_IN,.uid=1000,
			.source=first,.source_family=AF_INET},
			query_done,&result,&held_source_a);
		test_check(&tests,r==0&&result==0x55&&held_source_a,
			"hold the first source slot");
		result=0x55;
		r=dnsd_query_start(&d,&(dnsd_request){
			.name="missing.test",.type=DNS_TYPE_A,
			.class_=DNS_CLASS_IN,.uid=1000,
			.source=second,.source_family=AF_INET},
			query_done,&result,&held_source_b);
		test_check(&tests,r==0&&result==0x55&&held_source_b,
			"hold the second source slot");
		if(held_source_a)dnsd_job_cancel(&d,held_source_a);
		for(size_t cycle=0;cycle<33;cycle++){
			uint8_t address[4]={198,51,103,(uint8_t)(cycle+1)};
			result=0x55;
			r=dnsd_query_start(&d,&(dnsd_request){
				.name="missing.test",.type=DNS_TYPE_A,
				.class_=DNS_CLASS_IN,.uid=1000,
			.source=address,.source_family=AF_INET},
				query_done,&result,&job);
			test_check(&tests,r==0&&result==0x55&&job,
				"rotate sources through the released middle slot");
			if(job)dnsd_job_cancel(&d,job);
		}
		if(held_source_b)dnsd_job_cancel(&d,held_source_b);
	}
	if(server>=0)close(server);
	if(aliases_added)(void)loopback_alias(upstream_address,false);
	cJSON_Delete(d.local);
	cJSON_Delete(d.hosts);
	free(d.jobs);
	{
		char link[NETD_ID_MAX+1];
		uint8_t address[4]={198,51,104,1};
		struct test_result malformed={0};

		memset(link,'x',sizeof(link)-1);
		link[sizeof(link)-1]=0;
		memset(&d,0,sizeof(d));
		d.local=cJSON_CreateArray();
		d.hosts=cJSON_CreateArray();
		d.jobs=calloc(DNSD_MAX_INFLIGHT,sizeof(*d.jobs));
		d.nlinks=1;
		strlcpy(d.links[0].id,"l1",sizeof(d.links[0].id));
		d.links[0].default_route=true;
		d.links[0].nservers=1;
		d.links[0].servers[0].family=AF_INET;
		d.links[0].servers[0].port=53;
		inet_pton(AF_INET,"198.51.100.1",
			d.links[0].servers[0].address);
		d.timeout_ms=5000;
		d.attempts=1;
		test_check(&malformed,!loopback_alias("198.51.100.1",true),
			"route the malformed-query forwarder");
		test_check(&malformed,d.local&&d.hosts&&d.jobs,
			"allocate malformed source query fixtures");
		if(d.jobs){
			for(size_t cycle=0;cycle<DNSD_SOURCE_LIMIT;cycle++){
				result=0x55;
				r=dnsd_query_start(&d,&(dnsd_request){
					.name="pending.test",.type=DNS_TYPE_A,
					.class_=DNS_CLASS_IN,.uid=1000,.link=link,
					.source=address,.source_family=AF_INET},
					query_done,&result,&job);
				test_check(&malformed,r==EINVAL&&result==0x55,
					"reject an overlong link after source validation");
			}
			test_check(&malformed,d.inflight==0&&
				d.nsource_inflight==0,
				"malformed queries release every source slot");
			result=0x55;
			r=dnsd_query_start(&d,&(dnsd_request){
				.name="pending.test",.type=DNS_TYPE_A,
				.class_=DNS_CLASS_IN,.uid=1000,.link="l1",
				.source=address,.source_family=AF_INET},
				query_done,&result,&job);
			test_check(&malformed,r==0&&result==0x55&&job,
				"accept a valid query after malformed requests");
			if(job)dnsd_job_cancel(&d,job);
			test_check(&malformed,d.inflight==0&&
				d.nsource_inflight==0,
				"the valid query releases its source slot");
		}
		cJSON_Delete(d.local);
		cJSON_Delete(d.hosts);
		free(d.jobs);
		(void)loopback_alias("198.51.100.1",false);
		tests.failed+=malformed.failed;
	}
	return (int)tests.failed;
}

static int test_udp_socket_failure(void){
	static dnsd d;
	static const char upstream_address[]="198.51.100.1";
	static uint8_t query[512],answer[512];
	size_t query_length=0,answer_length=0;
	uint32_t ttl=0;
	struct test_result tests={0};

	memset(&d,0,sizeof(d));
	d.local=cJSON_CreateArray();
	d.hosts=cJSON_CreateArray();
	d.nlinks=1;
	strlcpy(d.links[0].id,"l1",sizeof(d.links[0].id));
	d.links[0].servers[0].family=AF_INET;
	d.links[0].servers[0].port=53;
	inet_pton(AF_INET,upstream_address,d.links[0].servers[0].address);
	d.links[0].nservers=1;
	d.links[0].default_route=true;
	d.attempts=1;
	test_check(&tests,dns_wire_query("missing.test",DNS_TYPE_A,
		DNS_CLASS_IN,0x1234,query,sizeof(query),&query_length)==0,
		"build a forwarding query");
	dnsd_test_set_socket_error(ENOMEM);
	test_check(&tests,dnsd_forward(&d,&d.links[0],"missing.test",
		DNS_TYPE_A,DNS_CLASS_IN,answer,sizeof(answer),&answer_length,
		&ttl,net_now_ms())==ENOMEM&&
		dnsd_test_socket_allocations()==0,
		"release the UDP buffer when socket creation fails");
	cJSON_Delete(d.local);
	cJSON_Delete(d.hosts);
	return (int)tests.failed;
}

static int test_final_negative_header(void){
	static dnsd d;
	dnsd_job*job=NULL;
	uint8_t packet[sizeof(negative_packet)];
	int result=EPROTO;
	struct test_result tests={0};

	memcpy(packet,negative_packet,sizeof(packet));
	packet[0]=0xbe;
	packet[1]=0xef;
	if(setup_negative_job(&d,&job,&result,packet,sizeof(packet))){
		cleanup_negative_job(&d);
		return 1;
	}
	dnsd_test_job_accept(job,net_now_ms());
	test_check(&tests,result==0&&job->out_length==sizeof(packet)&&
		job->out[0]==0x12&&job->out[1]==0x34&&!(job->out[2]&1U),
		"restore the client header on the final upstream negative");
	cleanup_negative_job(&d);
	return (int)tests.failed;
}

static int test_nodata_no_advance(void){
	static dnsd d;
	dnsd_job*job=NULL;
	uint8_t packet[sizeof(negative_packet)];
	int result=EPROTO;
	struct test_result tests={0};

	memcpy(packet,negative_packet,sizeof(packet));
	packet[3]=0x80;
	if(setup_negative_job(&d,&job,&result,packet,sizeof(packet))){
		cleanup_negative_job(&d);
		return 1;
	}
	dnsd_test_job_accept(job,net_now_ms());
	test_check(&tests,result==0&&job->candidate==0&&
		!strcmp(job->question.name,"foo.test")&&(job->out[3]&15U)==0,
		"keep the first search candidate on upstream NODATA");
	cleanup_negative_job(&d);
	return (int)tests.failed;
}

static int test_cached_nodata_no_advance(void){
	static dnsd d;
	dnsd_job*job=NULL;
	uint8_t packet[sizeof(negative_packet)];
	struct dnsd_request request={
		.name="foo.test",.type=DNS_TYPE_A,.class_=DNS_CLASS_IN,
		.uid=1000,.search=true,
	};
	int result=EPROTO,r;
	struct test_result tests={0};

	memcpy(packet,negative_packet,sizeof(packet));
	packet[3]=0x80;
	memset(&d,0,sizeof(d));
	d.local=cJSON_CreateArray();
	d.hosts=cJSON_CreateArray();
	d.nlinks=1;
	strlcpy(d.links[0].id,"l1",sizeof(d.links[0].id));
	d.links[0].default_route=true;
	d.links[0].scope=1;
	d.links[0].nservers=1;
	d.links[0].servers[0].family=AF_INET;
	d.links[0].servers[0].port=53;
	d.links[0].nsearch=1;
	strlcpy(d.links[0].search[0],"s1.test",DNSD_NAME_MAX);
	d.ndots=1;
	d.attempts=1;
	d.max_ttl=3600;
	d.max_negative_ttl=300;
	test_check(&tests,dnsd_cache_store(&d,"foo.test",DNS_TYPE_A,
		DNS_CLASS_IN,1,d.generation,packet,sizeof(packet),
		net_now_ms())==0,"store a cached NODATA response");
	r=dnsd_query_start(&d,&request,query_done,&result,&job);
	test_check(&tests,r==0&&result==0&&d.hits==1&&d.misses==0,
		"keep the first search candidate on cached NODATA");
	dnsd_job_close_all(&d);
	cJSON_Delete(d.local);
	cJSON_Delete(d.hosts);
	return (int)tests.failed;
}

static int test_edns_rcode_no_advance(void){
	static dnsd d;
	dnsd_job*job=NULL;
	uint8_t packet[sizeof(negative_packet)+11];
	size_t length=negative_with_opt(packet,1);
	int result=EPROTO;
	struct test_result tests={0};

	if(setup_negative_job(&d,&job,&result,packet,length)){
		cleanup_negative_job(&d);
		return 1;
	}
	dnsd_test_job_accept(job,net_now_ms());
	test_check(&tests,result==0&&job->candidate==0&&
		!strcmp(job->question.name,"foo.test"),
		"keep the first candidate on a non-NXDOMAIN extended RCODE");
	cleanup_negative_job(&d);
	return (int)tests.failed;
}

static int test_edns_cached_rcode_no_advance(void){
	static dnsd d;
	dnsd_job*job=NULL;
	uint8_t packet[sizeof(negative_packet)+11];
	size_t length=negative_with_opt(packet,1);
	struct dnsd_request request={
		.name="foo.test",.type=DNS_TYPE_A,.class_=DNS_CLASS_IN,
		.uid=1000,.search=true,
	};
	int result=EPROTO,r;
	struct test_result tests={0};
	uint16_t cached_rcode=0;
	bool stored;

	if(setup_negative_job(&d,&job,&result,packet,length)){
		cleanup_negative_job(&d);
		return 1;
	}
	d.links[0].nsearch=1;
	strlcpy(d.links[0].search[0],"s1.test",DNSD_NAME_MAX);
	d.max_ttl=3600;
	d.max_negative_ttl=300;
	dnsd_test_job_accept(job,net_now_ms());
	stored=d.ncache==1&&d.cache[0].used;
	test_check(&tests,result==0&&stored,
		"store the EDNS extended RCODE response in cache");
	if(stored&&!dns_wire_rcode(d.cache[0].packet,d.cache[0].length,
	   &cached_rcode))
		test_check(&tests,cached_rcode==19,
			"preserve the EDNS extended RCODE in cache");
	else
		test_check(&tests,false,
			"preserve the EDNS extended RCODE in cache");
	test_check(&tests,stored&&d.cache[0].scope==1&&
		d.cache[0].generation==d.generation&&
		dns_wire_name_equal(d.cache[0].name,"foo.test")&&
		d.cache[0].expire_ms>net_now_ms(),
		"match the cached EDNS response to the second query");
	r=dnsd_query_start(&d,&request,query_done,&result,&job);
	test_check(&tests,r==0, "start the cached EDNS query");
	test_check(&tests,result==0, "complete the cached EDNS query");
	test_check(&tests,job==NULL,
		"finish the cached EDNS query without an upstream job");
	test_check(&tests,d.hits==1,
		"count the cached EDNS extended RCODE hit");
	test_check(&tests,d.misses==0,
		"keep the first candidate on a cached EDNS extended RCODE");
	cleanup_negative_job(&d);
	return (int)tests.failed;
}

__attribute__((noinline)) static int run_dns_bus_tests(void){
	return test_query_slots()+test_inflight_reuse()+
		test_configured_families()+test_final_negative_header()+
		test_nodata_no_advance()+test_cached_nodata_no_advance()+
		test_edns_rcode_no_advance()+test_edns_cached_rcode_no_advance()+
		test_udp_socket_failure()+test_lease_copy()+
		test_nonblocking_query()+test_forwarded_answer()+
		test_tcp_frame_bounds()+test_spoofed_answers()+test_udp_limits();
}

static int test_configured_families(void)
{
	static uint8_t buffer[256];
	bool configured4, configured6;
	struct test_result tests = {0};
	static const struct {
		bool configured4, configured6;
		bool expected4, expected6;
		const char *name;
	} cases[] = {
		{true, false, true, false,
		 "decode IPv4-only configuration booleans"},
		{false, true, false, true,
		 "decode IPv6-only configuration booleans"},
	};
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		const void *data;
		size_t length;
		ipcbus_writer w;

		ipcbus_writer_init(&w, buffer, sizeof(buffer));
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w, "configured4");
		ipcbus_write_bool(&w, cases[i].configured4);
		ipcbus_write_key(&w, "configured6");
		ipcbus_write_bool(&w, cases[i].configured6);
		ipcbus_write_map_end(&w);
		test_check(&tests,
			   ipcbus_writer_finish(&w, &data, &length) == 0 &&
			   dnsd_test_configured_families(
				   ipcbus_view_root(data, length, NULL),
				   &configured4, &configured6) == 0 &&
			   configured4 == cases[i].expected4 &&
			   configured6 == cases[i].expected6, cases[i].name);
	}
	return (int)tests.failed;
}

static int test_lease_copy(void){
	static uint8_t buffer[8192];
	static const size_t too_large=256U*1024U+1U;
	ipcbus_writer w;
	const void*data;
	size_t length=0;
	void*large=calloc(1,too_large);
	cJSON*json=NULL;
	struct test_result tests={0};
	ipcbus_writer_init(&w,buffer,sizeof(buffer));
	ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_string(&w,"192.0.2.30");
	ipcbus_write_key(&w,"hostname");ipcbus_write_string(&w,"host");
	ipcbus_write_key(&w,"state");ipcbus_write_string(&w,"bound");
	ipcbus_write_map_end(&w);
	ipcbus_write_array_end(&w);
	test_check(&tests,ipcbus_writer_finish(&w,&data,&length)==0&&
		(json=netd_dns_bus_json(data,length))&&cJSON_IsArray(json)&&
		cJSON_GetArraySize(json)==1,"parse a copied dhcpd lease value");
	cJSON_Delete(json);
	test_check(&tests,large&&!netd_dns_bus_json(large,too_large),
		"refuse dhcpd shared memory past the lease bound");
	free(large);
	return (int)tests.failed;
}


static int bind_ipv4(const char*address,uint16_t port,int type,uint16_t*port_out){
	int fd=socket(AF_INET,type|SOCK_CLOEXEC|SOCK_NONBLOCK,0),one=1;
	struct sockaddr_in local={.sin_family=AF_INET,.sin_port=htons(port)};
	socklen_t length=sizeof(local);
	if(fd<0)return -1;
	(void)one;
	if(inet_pton(AF_INET,address,&local.sin_addr)!=1||
	   bind(fd,(struct sockaddr*)&local,sizeof(local))<0||
	   (type==SOCK_STREAM&&listen(fd,4)<0)||
	   getsockname(fd,(struct sockaddr*)&local,&length)<0){
		close(fd);
		return -1;
	}
	if(port_out)*port_out=ntohs(local.sin_port);
	return fd;
}

static int loopback_alias(const char*address,bool add){
	struct aux_ifaddrreq request={0};
	struct sockaddr_in value={.sin_family=AF_INET};
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0),r;
	if(fd<0)return errno;
	strlcpy(request.ifar_name,"lo",sizeof(request.ifar_name));
	if(inet_pton(AF_INET,address,&value.sin_addr)!=1){
		close(fd);
		return EINVAL;
	}
	memcpy(&request.ifar_addr,&value,sizeof(value));
	if(add){
		inet_pton(AF_INET,"255.0.0.0",&value.sin_addr);
		memcpy(&request.ifar_netmask,&value,sizeof(value));
		inet_pton(AF_INET,"127.255.255.255",&value.sin_addr);
		memcpy(&request.ifar_broadaddr,&value,sizeof(value));
		inet_pton(AF_INET,address,&value.sin_addr);
		memcpy(&request.ifar_addr,&value,sizeof(value));
	}
	r=ioctl(fd,add?AUX_SIOCAIFADDR:AUX_SIOCDIFADDR,&request);
	r=r<0?errno:0;
	close(fd);
	return r;
}

static void dnsd_listener_test_init(dnsd*d,uint16_t listener_port,int type,
	const char*upstream,uint16_t upstream_port){
	dnsd_listener*l;
	memset(d,0,sizeof(*d));
	d->local=cJSON_CreateArray();
	d->hosts=cJSON_CreateArray();
	d->nlinks=1;
	strlcpy(d->links[0].id,"l1",sizeof(d->links[0].id));
	d->links[0].servers[0].family=AF_INET;
	d->links[0].servers[0].port=upstream_port;
	inet_pton(AF_INET,upstream,d->links[0].servers[0].address);
	strlcpy(d->links[0].servers[0].text,upstream,
		sizeof(d->links[0].servers[0].text));
	d->links[0].nservers=1;
	d->links[0].subnets[0].prefix=8;
	d->links[0].subnets[0].network=0x7f000000U;
	d->links[0].subnets[0].broadcast=0x7fffffffU;
	d->links[0].nsubnets=1;
	d->links[0].default_route=true;
	d->links[0].scope=1;
	d->timeout_ms=500;
	d->attempts=1;
	l=&d->listeners[0];
	l->family=AF_INET;
	l->port=listener_port;
	inet_pton(AF_INET,"127.0.0.1",l->address);
	strlcpy(l->text,"127.0.0.1",sizeof(l->text));
	strlcpy(l->link,"l1",sizeof(l->link));
	l->udp=l->tcp=-1;
	if(type==SOCK_DGRAM)l->udp=bind_ipv4("127.0.0.1",listener_port,
		SOCK_DGRAM,&l->port);
	else l->tcp=bind_ipv4("127.0.0.1",listener_port,SOCK_STREAM,&l->port);
	d->nlisteners=1;
}

static dnsd_tcp_client*tcp_client_ipv4(dnsd*d,const char*source){
	struct sockaddr_in want={.sin_family=AF_INET},got;
	socklen_t length;
	if(inet_pton(AF_INET,source,&want.sin_addr)!=1)return NULL;
	for(size_t i=0;i<d->ntcp;i++){
		length=sizeof(got);
		if(!d->tcp[i].used||d->tcp[i].family!=AF_INET||
		   getpeername(d->tcp[i].fd,(struct sockaddr*)&got,&length))
			continue;
		if(!memcmp(&got.sin_addr,&want.sin_addr,sizeof(want.sin_addr)))
			return &d->tcp[i];
	}
	return NULL;
}

static __attribute__((noinline)) int test_forwarded_answer(void){
	static const char upstream_address[]="203.0.113.1";
	static dnsd d;
	struct sockaddr_in upstream_addr,from;
	socklen_t from_length=sizeof(from);
	struct pollfd fds[8];
	uint8_t query[512],answer[512];
	size_t query_length=0,answer_length=0,count=0;
	int upstream,client,listener,r=1,error;
	bool replied=false;
	struct test_result tests={0};
	error=loopback_alias(upstream_address,true);
	test_check(&tests,!error,"give the forwarding test a non-loopback upstream");
	if(error)return 1;
	upstream=bind_ipv4(upstream_address,0,SOCK_DGRAM,NULL);
	if(upstream<0)goto join;
	{
		socklen_t length=sizeof(upstream_addr);
		(void)getsockname(upstream,(struct sockaddr*)&upstream_addr,&length);
	}
	dnsd_listener_test_init(&d,0,SOCK_DGRAM,upstream_address,
		ntohs(upstream_addr.sin_port));
	listener=d.listeners[0].udp;
	client=bind_ipv4("127.0.0.1",0,SOCK_DGRAM,NULL);
	if(listener<0||client<0||dns_wire_query("forwarded.test",DNS_TYPE_A,
	   DNS_CLASS_IN,0x1234,query,sizeof(query),&query_length)){
		r=1;
		goto done;
	}
	query[2]&=~(uint8_t)0x01;
	if(sendto(client,query,query_length,0,
	   (struct sockaddr*)&(struct sockaddr_in){.sin_family=AF_INET,
	   .sin_port=htons(d.listeners[0].port),.sin_addr={htonl(INADDR_LOOPBACK)}},
	   sizeof(struct sockaddr_in))<(ssize_t)query_length)goto done;
	for(uint64_t end=net_now_ms()+3000;net_now_ms()<end&&r;){
		size_t used=0,jobs=0;
		fds[used++]=(struct pollfd){.fd=client,.events=POLLIN};
		fds[used++]=(struct pollfd){.fd=upstream,.events=POLLIN};
		fds[used++]=(struct pollfd){.fd=listener,.events=POLLIN};
		if(dnsd_job_fds(&d,fds+used,ARRAY_SIZE(fds)-used,&jobs))goto done;
		used+=jobs;
		if(poll(fds,used,20)<0){
			if(errno==EINTR)continue;
			goto done;
		}
		if(fds[1].revents&POLLIN&&!replied){
			cJSON data;
			dns_local_record record;
			ssize_t got=recvfrom(upstream,answer,sizeof(answer),0,
				(struct sockaddr*)&from,&from_length);
			memset(&data,0,sizeof(data));
			data.type=cJSON_Object;
			cJSON_AddStringToObject(&data,"address","192.0.2.7");
			record=(dns_local_record){.name="forwarded.test",
				.type=DNS_TYPE_A,.class_=DNS_CLASS_IN,.ttl=60,
				.data=&data,.source="static"};
			if(got<0||dns_wire_answer(answer,(size_t)got,&record,1,0,
			   answer,sizeof(answer),&answer_length)||
			   sendto(upstream,answer,answer_length,0,
			    (struct sockaddr*)&from,from_length)<0)goto done;
			replied=true;
		}
		if(fds[2].revents&POLLIN)
			(void)dnsd_listener_data(&d,listener,POLLIN,net_now_ms());
		for(size_t i=3;i<used;i++)
			if(fds[i].revents)
				(void)dnsd_job_data(&d,fds[i].fd,fds[i].revents,
					net_now_ms());
		if(fds[0].revents&POLLIN){
			ssize_t got=recv(client,answer,sizeof(answer),0);
			if(got>=12){
				r=(answer[0]!=(uint8_t)(0x1234>>8)||
				   answer[1]!=(uint8_t)0x1234||
				   (answer[2]&1U))?1:0;
				count=(size_t)got;
			}
		}
		(void)dnsd_job_poll(&d,net_now_ms());
		(void)dnsd_listener_poll(&d,net_now_ms());
	}
	test_check(&tests,r==0&&replied&&count>=12,
		"restore the client's ID and RD flag on a forwarded UDP answer");
	r=0;
done:
	if(listener>=0){close(listener);d.listeners[0].udp=-1;}
	if(client>=0)close(client);
	if(upstream>=0)close(upstream);
	dnsd_job_close_all(&d);
	cJSON_Delete(d.local);
	cJSON_Delete(d.hosts);
join:
	(void)loopback_alias(upstream_address,false);
	return (int)tests.failed;
}

static __attribute__((noinline)) int test_spoofed_answers(void){
	static dnsd d;
	static const char address[]="203.0.113.1";
	struct test_result tests={0};
	int error=loopback_alias(address,true);
	test_check(&tests,!error,"M1: create the spoofed-answer upstream");
	if(error)return 1;
	for(unsigned kind=0;kind<3;kind++){
		struct sockaddr_in upstream_address,from,peer;
		socklen_t size=sizeof(upstream_address),from_size=sizeof(from);
		socklen_t peer_size=sizeof(peer);
		uint8_t query[512],answer[512],bad[512];
		size_t length=0;
		dnsd_job*job=NULL;
		struct pollfd ready;
		int result=0x55,upstream=-1,spoof=-1,fd=-1;
		uint64_t deadline=0;
		ssize_t got;
		upstream=bind_ipv4(address,0,SOCK_DGRAM,NULL);
		spoof=bind_ipv4(address,0,SOCK_DGRAM,NULL);
		test_check(&tests,upstream>=0&&spoof>=0,"M1: bind reply sources");
		if(upstream<0||spoof<0)goto release;
		if(getsockname(upstream,(struct sockaddr*)&upstream_address,&size))
			goto release;
		dnsd_listener_test_init(&d,0,SOCK_DGRAM,address,
			ntohs(upstream_address.sin_port));
		test_check(&tests,!dnsd_query_start(&d,&(dnsd_request){
			.name="spoof.test",.type=DNS_TYPE_A,.class_=DNS_CLASS_IN,
			.uid=0},query_done,&result,&job)&&job,
			"M1: start an isolated upstream attempt");
		if(!job)goto close_jobs;
		fd=job->fd;deadline=job->deadline;
		if(!kind)test_check(&tests,
			!getpeername(fd,(struct sockaddr*)&peer,&peer_size)&&
			peer.sin_port==upstream_address.sin_port&&
			peer.sin_addr.s_addr==upstream_address.sin_addr.s_addr,
			"M1: connect the upstream UDP peer for kernel filtering");
		ready=(struct pollfd){.fd=upstream,.events=POLLIN};
		if(poll(&ready,1,200)!=1)goto close_jobs;
		got=recvfrom(upstream,query,sizeof(query),0,
			(struct sockaddr*)&from,&from_size);
		if(got<0||dns_wire_answer(query,(size_t)got,NULL,0,0,
		   answer,sizeof(answer),&length))goto close_jobs;
		memcpy(bad,answer,length);
		if(kind==1)bad[1]^=1;
		if(kind==2)bad[13]^=1;
		if(sendto(kind?upstream:spoof,bad,length,0,
		   (struct sockaddr*)&from,from_size)<0)goto close_jobs;
		ready=(struct pollfd){.fd=fd,.events=POLLIN};
		(void)poll(&ready,1,30);
		(void)dnsd_job_data(&d,fd,ready.revents,net_now_ms());
		test_check(&tests,job->used&&job->fd==fd&&job->server==0&&
			job->deadline==deadline&&result==0x55,
			kind==0?"M1: wrong source leaves the attempt and deadline intact":
			kind==1?"M1: wrong ID leaves the attempt and deadline intact":
			"M1: wrong question leaves the attempt and deadline intact");
		if(job->used){
			(void)sendto(upstream,answer,length,0,
				(struct sockaddr*)&from,from_size);
			ready=(struct pollfd){.fd=fd,.events=POLLIN};
			if(poll(&ready,1,200)==1)
				(void)dnsd_job_data(&d,fd,ready.revents,net_now_ms());
		}
		test_check(&tests,result==0,"M1: accept a valid answer after a spoof");
	close_jobs:
		dnsd_job_close_all(&d);
		if(d.listeners[0].udp>=0)close(d.listeners[0].udp);
		cJSON_Delete(d.local);cJSON_Delete(d.hosts);
		dnsd_cache_clear(&d);
	release:
		if(upstream>=0)close(upstream);
		if(spoof>=0)close(spoof);
	}
	(void)loopback_alias(address,false);
	return (int)tests.failed;
}

static __attribute__((noinline)) int test_udp_limits(void){
	static dnsd d;
	static const struct{uint16_t size;bool opt;size_t maximum;}cases[]={
		{0,false,512},{512,true,512},{600,true,600},
		{4096,true,1232},{4096,false,512},
	};
	struct test_result tests={0};
	static uint8_t query[512],answer[4096];
	char text[201];
	cJSON*item,*data,*strings;
	struct sockaddr_in target={.sin_family=AF_INET,
		.sin_addr={htonl(INADDR_LOOPBACK)}};
	int client,listener;
	dnsd_listener_test_init(&d,0,SOCK_DGRAM,"203.0.113.1",9);
	listener=d.listeners[0].udp;
	client=bind_ipv4("127.0.0.1",0,SOCK_DGRAM,NULL);
	test_check(&tests,listener>=0&&client>=0,"L5: bind the UDP limit fixture");
	if(listener<0||client<0)goto done;
	target.sin_port=htons(d.listeners[0].port);
	item=record("large.test","TXT","unused","","static",0);
	data=cJSON_GetObjectItemCaseSensitive(item,"data");
	strings=cJSON_AddArrayToObject(data,"strings");
	memset(text,'x',sizeof(text)-1);text[sizeof(text)-1]=0;
	for(unsigned i=0;i<8;i++)cJSON_AddItemToArray(strings,cJSON_CreateString(text));
	cJSON_AddItemToArray(d.local,item);
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		size_t length=0;
		struct pollfd ready={.fd=client,.events=POLLIN};
		ssize_t got=-1;
		int r=cases[i].size?dns_wire_query_edns("large.test",DNS_TYPE_TXT,
			DNS_CLASS_IN,cases[i].size,0x1234,query,sizeof(query),&length):
			dns_wire_query("large.test",DNS_TYPE_TXT,DNS_CLASS_IN,
				0x1234,query,sizeof(query),&length);
		if(cases[i].size&&!cases[i].opt){
			if(r||length<10||length>sizeof(query))r=EINVAL;
			else{query[length-10]=0xfd;query[length-9]=0xe8;}
		}
		if(!r&&sendto(client,query,length,0,(struct sockaddr*)&target,
		   sizeof(target))==(ssize_t)length){
			(void)dnsd_listener_data(&d,listener,POLLIN,net_now_ms());
			if(poll(&ready,1,200)==1)got=recv(client,answer,sizeof(answer),0);
		}
		test_check(&tests,got>=12&&(size_t)got<=cases[i].maximum&&
			(answer[2]&2U)&&!(answer[3]&15U),
			!cases[i].size?"L5: truncate a non-EDNS answer to 512 bytes":
			!cases[i].opt?"L5: a non-OPT additional record keeps the 512-byte limit":
			cases[i].size==600?"L5: respect the advertised 600-byte UDP limit":
			cases[i].size==4096?"L5: cap advertised UDP size at 1232 bytes":
			"L5: respect the advertised 512-byte UDP limit");
	}
	{
		size_t length=0;
		struct pollfd ready={.fd=client,.events=POLLIN};
		d.links[0].nsubnets=0;
		(void)dns_wire_query("large.test",DNS_TYPE_TXT,DNS_CLASS_IN,
			0x1234,query,sizeof(query),&length);
		(void)sendto(client,query,length,0,(struct sockaddr*)&target,sizeof(target));
		(void)dnsd_listener_data(&d,listener,POLLIN,net_now_ms());
		test_check(&tests,poll(&ready,1,50)==0,
			"L5: silently drop a query from a disallowed source");
	}
	{
		static const char source[]="203.0.113.2";
		struct sockaddr_in local={.sin_family=AF_INET};
		int tcp=bind_ipv4("127.0.0.1",d.listeners[0].port,SOCK_STREAM,NULL);
		int peer=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
		struct pollfd ready={.fd=peer,.events=POLLOUT};
		size_t length=0;
		ssize_t got=-1;
		uint64_t deadline;
		dnsd_tcp_client*revoked=NULL;
		int alias=loopback_alias(source,true);
		inet_pton(AF_INET,source,&local.sin_addr);
		d.links[0].nsubnets=1;
		d.links[0].subnets[0].network=0xcb007102U;
		d.links[0].subnets[0].broadcast=0xcb007102U;
		d.listeners[0].tcp=tcp;
		if(!alias&&tcp>=0&&peer>=0&&
		   bind(peer,(struct sockaddr*)&local,sizeof(local))==0&&
		   (connect(peer,(struct sockaddr*)&target,sizeof(target))==0||
		    errno==EINPROGRESS)&&poll(&ready,1,200)==1){
			deadline=net_now_ms()+200;
			do{
				(void)dnsd_listener_data(&d,tcp,POLLIN,net_now_ms());
				revoked=tcp_client_ipv4(&d,source);
				if(!revoked)usleep(1000);
			}while(!revoked&&net_now_ms()<deadline);
			if(revoked){
				d.links[0].nsubnets=0;
				(void)dns_wire_query("large.test",DNS_TYPE_TXT,DNS_CLASS_IN,
					0x1234,query+2,sizeof(query)-2,&length);
				query[0]=(uint8_t)(length>>8);query[1]=(uint8_t)length;
				if(write(peer,query,length+2)==(ssize_t)(length+2)){
					deadline=net_now_ms()+200;
					do{
						(void)dnsd_listener_data(&d,revoked->fd,
							POLLIN|POLLOUT,net_now_ms());
						ready.events=POLLIN;
						if(poll(&ready,1,10)==1){
							got=recv(peer,answer,sizeof(answer),0);
							if(got<=0)break;
						}
					}while(net_now_ms()<deadline);
				}
			}
		}
		test_check(&tests,revoked&&got==0,
			"L5: close a revoked TCP source without REFUSED");
		if(peer>=0)close(peer);
		if(!alias)(void)loopback_alias(source,false);
	}
done:
	if(client>=0)close(client);
	dnsd_listener_close(&d);dnsd_job_close_all(&d);dnsd_cache_clear(&d);
	cJSON_Delete(d.local);cJSON_Delete(d.hosts);
	return (int)tests.failed;
}

static __attribute__((noinline)) int test_tcp_frame_bounds(void){
	static dnsd d;
	uint8_t frame[4];
	uint8_t byte;
	ssize_t got;
	int listener,client,r=1,error;
	struct test_result tests={0};
	error=loopback_alias("203.0.113.1",true);
	test_check(&tests,!error,"give the TCP framing test a non-loopback upstream");
	if(error)return 1;
	dnsd_listener_test_init(&d,0,SOCK_STREAM,"203.0.113.1",53);
	listener=d.listeners[0].tcp;
	client=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
	if(listener<0||client<0||
	   (connect(client,(struct sockaddr*)&(struct sockaddr_in){.sin_family=AF_INET,
	   .sin_port=htons(d.listeners[0].port),.sin_addr={htonl(INADDR_LOOPBACK)}},
	   sizeof(struct sockaddr_in))<0&&errno!=EINPROGRESS))goto done;
	frame[0]=0xff;frame[1]=0xff;
	if(write(client,frame,2)!=2)goto done;
	for(uint64_t end=net_now_ms()+2000;net_now_ms()<end&&r;){
		(void)dnsd_listener_data(&d,listener,POLLIN,net_now_ms());
		if(d.ntcp&&d.tcp[0].used)
			(void)dnsd_listener_data(&d,d.tcp[0].fd,POLLIN,net_now_ms());
		(void)dnsd_listener_poll(&d,net_now_ms());
		got=read(client,&byte,1);
		if(!got||(got<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK))r=0;
		if(r)usleep(10000);
	}
	test_check(&tests,r==0,"close a TCP client whose DNS frame exceeds the bound");
	r=0;
done:
	if(listener>=0){close(listener);d.listeners[0].tcp=-1;}
	if(client>=0)close(client);
	dnsd_job_close_all(&d);
	cJSON_Delete(d.local);
	cJSON_Delete(d.hosts);
	(void)loopback_alias("203.0.113.1",false);
	return (int)tests.failed;
}

static int test_nonblocking_query(void){
	static dnsd d;
	static const char upstream_address[]="203.0.113.1";
	dnsd_job*job=NULL;
	struct query_done_info blackhole={0};
	uint64_t start_ms,after_ms;
	int result=EPROTO,r,error;
	bool used=false;
	struct test_result tests={0};
	error=loopback_alias(upstream_address,true);
	test_check(&tests,!error,"give the blackhole test a routable upstream");
	if(error)return 1;
	uint16_t backup_port=0;
	int backup=bind_ipv4(upstream_address,0,SOCK_DGRAM,&backup_port);
	test_check(&tests,backup>=0,"bind the fallback DNS upstream");
	if(backup<0)goto release_alias;
	memset(&d,0,sizeof(d));
	d.local=cJSON_CreateArray();
	d.hosts=cJSON_CreateArray();
	d.nlinks=1;
	strlcpy(d.links[0].id,"l1",sizeof(d.links[0].id));
	d.links[0].servers[0].family=AF_INET;
	d.links[0].servers[0].port=53;
	inet_pton(AF_INET,upstream_address,d.links[0].servers[0].address);
	strlcpy(d.links[0].servers[0].text,upstream_address,
		sizeof(d.links[0].servers[0].text));
	d.links[0].servers[1].family=AF_INET;
	d.links[0].servers[1].port=backup_port;
	inet_pton(AF_INET,upstream_address,d.links[0].servers[1].address);
	strlcpy(d.links[0].servers[1].text,upstream_address,
		sizeof(d.links[0].servers[1].text));
	d.links[0].nservers=2;
	d.links[0].default_route=true;
	d.links[0].scope=1;
	d.timeout_ms=5000;
	d.attempts=1;
	dnsd_test_reset_wait_calls();
	start_ms=net_now_ms();
	{
		dnsd_request request={.name="blackhole.test",.type=DNS_TYPE_A,
			.class_=DNS_CLASS_IN,.uid=1000,.client_id=0x1234,
			.client_flags=0x0100};
		dnsd_test_set_socket_error(EAGAIN);
		test_check(&tests,dnsd_query_start(&d,&request,query_done_record,
			&blackhole,&job)==0&&job&&job->used&&
			blackhole.calls==0&&d.inflight==1&&
			dnsd_test_wait_calls()==0,
			"start despite one socket allocation returning EAGAIN");
		test_check(&tests,job&&job->state==DNSD_JOB_UDP&&job->server==1&&
			job->fd>=0,
			"immediately fail over after socket allocation EAGAIN");
	}
	after_ms=net_now_ms();
	{
		unsigned char packet[512];
		struct pollfd pfd={.fd=backup,.events=POLLIN};
		test_check(&tests,job&&poll(&pfd,1,200)==1&&
			recv(backup,packet,sizeof(packet),MSG_DONTWAIT)>12&&
			net_now_ms()<job->finish_ms,"backup receives the DNS query before expiry");
	}
	test_check(&tests,job&&
		job->finish_ms>=start_ms+DNSD_JOB_TOTAL_MS&&
		job->finish_ms<=after_ms+DNSD_JOB_TOTAL_MS,
		"bound the blackholed query by the total deadline");
	{
		cJSON*local=record("local.test","A","address","192.0.2.7",
			"static",0);
		dnsd_request request={.name="local.test",.type=DNS_TYPE_A,
			.class_=DNS_CLASS_IN,.uid=1001};
		result=EPROTO;
		test_check(&tests,dnsd_local_add_json(&d,local,"static",NULL,0)==0&&
			dnsd_query_start(&d,&request,query_done,&result,NULL)==0&&
			result==0&&blackhole.calls==0&&d.inflight==1,
			"answer another caller while a forwarded query is pending");
		cJSON_Delete(local);
	}
	if(job)dnsd_job_poll(&d,job->finish_ms);
	test_check(&tests,blackhole.calls==1&&blackhole.result==ETIMEDOUT&&
		job&&!job->used&&job->fd<0&&d.inflight==0,
		"time out the blackholed query and release its job");
	result=0x55;
	r=dnsd_query_start(&d,&(dnsd_request){.name="x",.type=DNS_TYPE_A,
		.class_=3,.uid=1000},query_done,&result,NULL);
	dnsd_job_close_all(&d);
	for(size_t i=0;d.jobs&&i<DNSD_MAX_INFLIGHT;i++)if(d.jobs[i].used)used=true;
	test_check(&tests,d.inflight==0&&r==EINVAL&&!used,
		"reject a non-IN class before allocating a query job");
	cJSON_Delete(d.local);
	cJSON_Delete(d.hosts);
	close(backup);
release_alias:
	(void)loopback_alias(upstream_address,false);
	return (int)tests.failed;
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
	d.nlinks=1;
	strlcpy(d.links[0].id,"l1_1",sizeof(d.links[0].id));
	strlcpy(d.links[0].local_domains[0],"test",
		sizeof(d.links[0].local_domains[0]));
	d.links[0].nlocal_domains=1;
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
	{
		cJSON*leases=cJSON_Parse("[{\"address\":\"192.0.2.20\","
			"\"hostname\":\"host\",\"state\":\"bound\","
			"\"expire_ms\":90000},"
			"{\"address\":\"192.0.2.21\",\"hostname\":\"www.example.com\","
			"\"state\":\"bound\",\"expire_ms\":90000}]");
		cJSON*local_json=cJSON_CreateArray();
		cJSON*no_domain=cJSON_CreateArray();
		test_check(&r,leases&&local_json&&no_domain,
			"build DHCP lease DNS inputs");
		netd_dns_add_lease_json(local_json,leases,"lan.test","l1",now);
		netd_dns_add_lease_json(no_domain,leases,NULL,"l1",now);
		test_check(&r,cJSON_GetArraySize(local_json)==2&&
			cJSON_GetArraySize(no_domain)==0,
			"publish only single-label leases under a configured domain");
		cJSON_Delete(no_domain);
		cJSON_Delete(local_json);
		cJSON_Delete(leases);
	}
	memset(&d,0,sizeof(d));
	d.local=cJSON_CreateArray();
	d.hosts=cJSON_CreateArray();
	d.nlinks=1;
	strlcpy(d.links[0].id,"l1",sizeof(d.links[0].id));
	strlcpy(d.links[0].domains[0],"corp.example",
		sizeof(d.links[0].domains[0]));
	d.links[0].ndomains=1;
	strlcpy(d.links[0].local_domains[0],"lan",
		sizeof(d.links[0].local_domains[0]));
	d.links[0].nlocal_domains=1;
	test_check(&r,dnsd_local_lookup(&d,"host.corp.example",DNS_TYPE_A,
		records,8,&count,&zone,now)==ENOENT&&!zone,
		"route domains are not authoritative local zones");
	test_check(&r,dnsd_local_lookup(&d,"foo.wlan",DNS_TYPE_A,records,8,
		&count,&zone,now)==ENOENT&&!zone&&
		dnsd_local_lookup(&d,"x.plan",DNS_TYPE_A,records,8,&count,&zone,
		now)==ENOENT&&!zone,"local zones match complete labels");
	test_check(&r,dnsd_local_lookup(&d,"host.lan",DNS_TYPE_A,records,8,
		&count,&zone,now)==ENOENT&&zone,
		"a local zone owns names below it");
	cJSON_Delete(d.local);
	cJSON_Delete(d.hosts);
	return (int)(r.failed+run_dns_bus_tests());
}
