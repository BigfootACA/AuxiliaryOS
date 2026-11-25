/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<fcntl.h>
#include<errno.h>
#include<netinet/in.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<unistd.h>
#include"../netd/netd.h"
#include"tests.h"

#define TEST_LOOPS 400U

static int open_fd_count(void){
	int count=0;
	for(int fd=0;fd<4096;fd++)
		if(fcntl(fd,F_GETFD)>=0)count++;
	return count;
}

static void check_url(struct test_result*r,const char*text,bool valid,
	uint16_t port,bool numeric){
	netd_probe_url url;
	int err=netd_probe_parse_url(text,&url);
	char name[320];
	snprintf(name,sizeof(name),"parse url %s",text);
	test_check(r,valid?!err:!!err,name);
	if(!err){
		test_check(r,url.port==port&&url.numeric==numeric,
			"url port and host kind");
	}
}

static int test_url_parse(void){
	struct test_result r={0};
	netd_probe_url url;
	char long_host[NETD_VALIDATE_HOST_MAX+16];
	char long_path[NETD_VALIDATE_PATH_MAX+16];
	check_url(&r,"http://example.com/generate_204",true,80,false);
	check_url(&r,"http://a..b/probe",false,80,false);
	check_url(&r,"http://.example/probe",false,80,false);
	{
		char label_url[96];
		char label[65];
		memset(label,'a',sizeof(label)-1);
		label[sizeof(label)-1]=0;
		snprintf(label_url,sizeof(label_url),"http://%s/probe",label);
		check_url(&r,label_url,false,80,false);
	}
	check_url(&r,"http://127.0.0.1:8080/probe",true,8080,true);
	check_url(&r,"http://host.local:65535/",true,65535,false);
	check_url(&r,"http://example.com./probe",false,0,false);
	check_url(&r,"http://host/../admin",false,0,false);
	check_url(&r,"http://255.255.255.255:65535/",true,65535,true);
	check_url(&r,"https://example.com/probe",false,0,false);
	check_url(&r,"http://",false,0,false);
	check_url(&r,"http://user@host/probe",false,0,false);
	check_url(&r,"http://[::1]/probe",false,0,false);
	check_url(&r,"http://host:0/probe",false,0,false);
	check_url(&r,"http://host:65536/probe",false,0,false);
	check_url(&r,"http://host:abc/probe",false,0,false);
	check_url(&r,"http://host/probe path",false,0,false);
	memset(long_host,'a',sizeof(long_host));
	long_host[NETD_VALIDATE_HOST_MAX+8]=0;
	memcpy(long_host,"http://",7);
	test_check(&r,netd_probe_parse_url(long_host,&url)==EINVAL,
		"reject an overlong host");
	memcpy(long_path,"http://h/",9);
	memset(long_path+9,'p',sizeof(long_path)-9);
	long_path[sizeof(long_path)-1]=0;
	test_check(&r,netd_probe_parse_url(long_path,&url)==EINVAL,
		"reject an overlong path");
	return (int)r.failed;
}

static void check_http(struct test_result*r,const char*text,bool parse_ok,
	unsigned status,bool location,const char*name){
	netd_probe_http http;
	int err=netd_probe_parse_http(text,strlen(text),&http);
	test_check(r,parse_ok?!err:!!err,name);
	if(!err){
		test_check(r,http.status==status&&http.has_location==location,
			"http status and location flag");
	}
}

static void check_dns_error(struct test_result*r,const unsigned char*data,
	size_t size,const char*host,int expected,const char*name){
	uint32_t address=0;
	int err=netd_probe_dns_parse(data,size,0x1234,host,1,&address,
		(uint32_t[4]){0});
	char detail[128];
	snprintf(detail,sizeof(detail),"%s (err=%d expected=%d address=%08x)",
		name,err,expected,ntohl(address));
	test_check(r,err==expected&&address==0,detail);
}

static int test_http_parse(void){
	struct test_result r={0};
	netd_probe_http http;
	static char oversized[NETD_VALIDATE_HEADER_MAX+64];
	static char long_location[900];
	check_http(&r,"HTTP/1.1 204 No Content\r\n\r\n",
		true,204,false,"parse a 204 with no header fields");
	check_http(&r,"HTTP/1.1 204\r\n\r\n",
		true,204,false,"parse a short 204 with no header fields");
	check_http(&r,"HTTP/1.1 200 OK\r\n\r\n",
		true,200,false,"parse a 200 with no header fields");
	check_http(&r,"HTTP/1.1 302 Found\r\n\r\n",
		true,302,false,"parse a 302 with no header fields");
	check_http(&r,"HTTP/1.1 204 No Content\n\n",false,0,false,
		"reject bare LF in a headerless reply");
	check_http(&r,"HTTP/1.1 204 No Content\r\nX: y\r\n\r\n",
		true,204,false,"parse a single header field");
	check_http(&r,"HTTP/1.1 204 No Content\r\nContent-Length: 0\r\n\r\n",
		true,204,false,"parse a 204 reply");
	check_http(&r,"HTTP/1.0 302 Found\r\nLocation: http://portal.test/login\r\n"
		"Content-Length: 0\r\n\r\n",true,302,true,"parse a captive redirect");
	test_check(&r,!netd_probe_parse_http(
		"HTTP/1.1 200 OK\r\nLoCaTiOn:  http://p.test/x \r\n\r\n",48,&http)&&
		http.status==200&&!strcmp(http.location,"http://p.test/x"),
		"match location case-insensitively and trim whitespace");
	test_check(&r,!netd_probe_parse_http(
		"HTTP/1.1 301 Moved\r\nLocation: first\r\nLocation: second\r\n\r\n",
		57,&http)&&!strcmp(http.location,"first"),
		"keep the first location header");
	check_http(&r,"HTTP/1.1 200 OK\r\nX: y\n\n",false,0,false,
		"reject bare LF line endings");
	check_http(&r,"HTTP/1.1 204 No Content\nX: y\r\n\r\n",false,0,false,
		"reject a bare LF status line");
	check_http(&r,"GARBAGE\r\n\r\n",false,0,false,
		"reject a non-http status line");
	check_http(&r,"HTTP/1.1 204",false,0,false,
		"reject a header block without terminator");
	check_http(&r,"HTTP/1.1 204 No Content\r\nX: y\r\n\r\nEXTRA",true,204,false,
		"ignore a bounded body after the header terminator");
	check_http(&r,"HTTP/1.1 302 Found\r\nLocation: http://portal.test/login\r\n"
		"\r\n<html>login</html>",true,302,true,
		"parse a captive redirect with a body");
	memset(oversized,'x',sizeof(oversized));
	memcpy(oversized,"HTTP/1.1 200 OK\r\n",17);
	test_check(&r,netd_probe_parse_http(oversized,sizeof(oversized),
		&http)==EMSGSIZE,"bound the parsed header buffer");
	snprintf(long_location,sizeof(long_location),
		"HTTP/1.1 302 Found\r\nLocation: http://p.test/%*s\r\n\r\n",
		(int)(sizeof(long_location)-60),"x");
	test_check(&r,netd_probe_parse_http(long_location,
		strlen(long_location),&http)==ENOBUFS,
		"reject an overlong location header");
	test_check(&r,!netd_probe_parse_http(
		"HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1/login\r\n\r\n",56,&http)&&
		http.has_location,"parse an internal captive redirect target");
	test_check(&r,!netd_probe_parse_http(
		"HTTP/1.1 302 Found\r\nLocation: http://10.0.0.1/login\r\n\r\n",55,&http)&&
		http.has_location,"parse a private captive redirect target");
	{
		static char many[2048];
		size_t used=0;
		used+=(size_t)snprintf(many,sizeof(many),
			"HTTP/1.1 200 OK\r\n");
		for(unsigned i=0;i<40&&used<sizeof(many)-20;i++)
			used+=(size_t)snprintf(many+used,sizeof(many)-used,
				"X-%u: value\r\n",i);
		used+=(size_t)snprintf(many+used,sizeof(many)-used,"\r\n");
		test_check(&r,netd_probe_parse_http(many,used,&http)==ENOBUFS,
			"limit the number of parsed headers");
	}
	return (int)r.failed;
}

static size_t dns_rr(unsigned char*buffer,size_t offset,unsigned type,
	const void*address,size_t address_len){
	buffer[offset++]=0xc0;buffer[offset++]=0x0c;
	buffer[offset++]=0;buffer[offset++]=(unsigned char)type;
	buffer[offset++]=0;buffer[offset++]=1;
	buffer[offset++]=0;buffer[offset++]=0;
	buffer[offset++]=0;buffer[offset++]=60;
	buffer[offset++]=0;buffer[offset++]=(unsigned char)address_len;
	memcpy(buffer+offset,address,address_len);
	return offset+address_len;
}

static size_t dns_answer(unsigned char*buffer,const unsigned char*query,
	size_t query_len,int rcode,bool with_a,uint32_t address){
	if(query_len<28)return 0;
	memcpy(buffer,query,query_len);
	buffer[2]=0x81;buffer[3]=(unsigned char)(rcode&0x0f);
	buffer[4]=0;buffer[5]=1;buffer[6]=0;buffer[7]=with_a?1:0;
	return with_a?dns_rr(buffer,query_len,1,&address,4):query_len;
}

static size_t dns_answer_aaaa(unsigned char*buffer,const unsigned char*query,
	size_t query_len,const void*address){
	if(query_len<28)return 0;
	memcpy(buffer,query,query_len);
	buffer[2]=0x81;buffer[3]=0;buffer[4]=0;buffer[5]=1;
	buffer[6]=0;buffer[7]=1;
	return dns_rr(buffer,query_len,28,address,16);
}

static size_t dns_answer_name(unsigned char*buffer,const unsigned char*query,
	size_t query_len,const char*owner,uint32_t address){
	const char*label=owner;
	size_t offset;
	memcpy(buffer,query,query_len);
	buffer[2]=0x81;
	buffer[3]=0;
	buffer[4]=0;
	buffer[5]=1;
	buffer[6]=0;
	buffer[7]=1;
	offset=query_len;
	while(*label){
		const char*dot=strchr(label,'.');
		size_t length=dot?(size_t)(dot-label):strlen(label);
		if(!length||length>63||offset+length+1>=NETD_VALIDATE_PACKET_MAX)
			return 0;
		buffer[offset++]=(unsigned char)length;
		memcpy(buffer+offset,label,length);
		offset+=length;
		if(!dot)break;
		label=dot+1;
	}
	if(!*label||offset+15>NETD_VALIDATE_PACKET_MAX)return 0;
	buffer[offset++]=0;
	buffer[offset++]=0;
	buffer[offset++]=1;
	buffer[offset++]=0;
	buffer[offset++]=1;
	buffer[offset++]=0;
	buffer[offset++]=0;
	buffer[offset++]=0;
	buffer[offset++]=60;
	buffer[offset++]=0;
	buffer[offset++]=4;
	memcpy(buffer+offset,&address,4);
	return offset+4;
}

static int test_validate_dns_wire(void){
	struct test_result r={0};
	unsigned char query[NETD_VALIDATE_PACKET_MAX];
	unsigned char reply[NETD_VALIDATE_PACKET_MAX];
	static const unsigned char raw_query[28]={
		0x12,0x34,0x01,0x00,0x00,0x01,0x00,0x00,
		0x00,0x00,0x00,0x00,0x05,'p','r','o',
		'b','e',0x04,'t','e','s','t',0x00,
		0x00,0x01,0x00,0x01,
	};
	size_t length=0,reply_len;
	uint32_t address=0;
	int build_err=netd_probe_dns_build("probe.test",0x1234,query,
		sizeof(query),&length);
	int parse_answer_err=0,parse_nx_err=0;
	test_check(&r,!build_err&&length==28&&
		query[0]==0x12&&query[1]==0x34&&query[5]==1&&
		query[24]==0&&query[25]==1&&query[26]==0&&query[27]==1,
		"build a bounded A query");
	memcpy(query,raw_query,sizeof(raw_query));
	length=sizeof(raw_query);
	reply_len=dns_answer(reply,raw_query,length,0,true,htonl(0x08080808));
	parse_answer_err=netd_probe_dns_parse(reply,reply_len,0x1234,
		"probe.test",1,&address,(uint32_t[4]){0});
	test_check(&r,!parse_answer_err&&address==htonl(0x08080808),
		"parse an A answer");
	reply_len=dns_answer(reply,query,length,3,false,0);
	parse_nx_err=netd_probe_dns_parse(reply,reply_len,0x1234,
		"probe.test",1,&address,(uint32_t[4]){0});
	test_check(&r,parse_nx_err==ENODATA,"map nxdomain to no data");
	test_check(&r,netd_probe_dns_parse(reply,8,0x1234,
		"probe.test",1,&address,(uint32_t[4]){0})==EPROTO,
		"reject a truncated reply");
	test_check(&r,netd_probe_dns_parse(reply,reply_len,0x4321,
		"probe.test",1,&address,(uint32_t[4]){0})==EILSEQ,
		"reject a mismatched query id");
	reply[reply_len-6]=0;
	reply[reply_len-5]=5;
	test_check(&r,netd_probe_dns_parse(reply,reply_len,0x1234,
		"probe.test",1,&address,(uint32_t[4]){0})==EPROTO,
		"reject an answer past the packet end");
	{
		unsigned char bad[NETD_VALIDATE_PACKET_MAX];
		reply_len=dns_answer(bad,query,length,0,true,htonl(0x08080808));
		bad[reply_len-16]=0xc0;
		bad[reply_len-15]=0xff;
		test_check(&r,netd_probe_dns_parse(bad,reply_len,0x1234,
			"probe.test",1,&address,(uint32_t[4]){0})==EPROTO,
			"reject an out-of-range compression pointer");
	}
	{
		static unsigned char oversized[NETD_VALIDATE_PACKET_MAX+1];
		test_check(&r,netd_probe_dns_parse(oversized,sizeof(oversized),
			0x1234,"probe.test",1,&address,(uint32_t[4]){0})==EINVAL,
			"reject an oversized DNS reply");
	}
	{
		unsigned char overflow[NETD_VALIDATE_PACKET_MAX];
		size_t overflow_len=length;
		memset(overflow,0,sizeof(overflow));
		memcpy(overflow,raw_query,overflow_len);
		overflow[2]=0x81;
		overflow[6]=0;overflow[7]=1;
		overflow[overflow_len++]=0xc0;overflow[overflow_len++]=0x0c;
		overflow[overflow_len++]=0;overflow[overflow_len++]=1;
		overflow[overflow_len++]=0;overflow[overflow_len++]=1;
		overflow[overflow_len++]=0;overflow[overflow_len++]=0;
		overflow[overflow_len++]=0;
		overflow[overflow_len++]=60;
		overflow[38]=0xff;overflow[39]=0xff;
		test_check(&r,netd_probe_dns_parse(overflow,40,0x1234,
			"probe.test",1,&address,(uint32_t[4]){0})==EPROTO,
			"reject a DNS answer RDLENGTH past the packet");
	}
	{
		unsigned char owner_reply[NETD_VALIDATE_PACKET_MAX];
		memcpy(query,raw_query,length);
		size_t owner_len=dns_answer_name(owner_reply,raw_query,length,
			"evil.test",htonl(0x08080808));
		test_check(&r,owner_len,"build an answer owner outside the query");
		check_dns_error(&r,owner_reply,owner_len,"probe.test",EPROTO,
			"reject an A answer owner outside the query");
		reply_len=dns_answer(reply,raw_query,length,0,true,
			htonl(0x7f000001));
		check_dns_error(&r,reply,reply_len,"probe.test",EACCES,
			"reject a DNS answer directed to loopback");
		reply_len=dns_answer(reply,raw_query,length,0,true,
			htonl(0xa9fe0001));
		check_dns_error(&r,reply,reply_len,"probe.test",EACCES,
			"reject a DNS answer directed to link-local");
		reply_len=dns_answer(reply,raw_query,length,0,true,
			htonl(0x0a000001));
		check_dns_error(&r,reply,reply_len,"probe.test",EACCES,
			"reject a DNS answer directed to a private address");
	}
	{
		unsigned char malformed[NETD_VALIDATE_PACKET_MAX];
		unsigned char aaaa_query[NETD_VALIDATE_PACKET_MAX];
		unsigned char public_aaaa[16]={0x20,0x01,0x48,0x60,0,0,0,0,
			0,0,0,0,0,0,0,1};
		uint32_t got_a[4]={0};
		size_t q=0,a=0;
		unsigned char short_question[27];
		memcpy(short_question,raw_query,sizeof(short_question));
		short_question[2]=0x81;
		test_check(&r,netd_probe_dns_parse(short_question,sizeof(short_question),
			0x1234,
			"probe.test",1,(uint32_t[4]){0},(uint32_t[4]){0})==EPROTO,
			"reject a question without its final four fields");
		test_check(&r,!netd_probe_dns_build("probe.test",0x1234,
			aaaa_query,sizeof(aaaa_query),&q),"build an AAAA query");
		aaaa_query[24]=0;aaaa_query[25]=28;
		a=dns_answer_aaaa(malformed,aaaa_query,q,public_aaaa);
		malformed[q+11]=4;
		test_check(&r,netd_probe_dns_parse(malformed,a-12,0x1234,"probe.test",28,
			(uint32_t[4]){0},(uint32_t[4]){0})==EPROTO,
			"reject an AAAA reply with A-sized RDATA");
		a=dns_answer_aaaa(malformed,aaaa_query,q,public_aaaa);
		test_check(&r,!netd_probe_dns_parse(malformed,a,0x1234,"probe.test",28,
			(uint32_t[4]){0},got_a)&&
			!memcmp(got_a,public_aaaa,16),
			"parse a public AAAA answer");
		public_aaaa[0]=0x20;public_aaaa[1]=1;public_aaaa[2]=0x0d;public_aaaa[3]=0xb8;
		a=dns_answer_aaaa(malformed+1,aaaa_query,q,public_aaaa);
		test_check(&r,netd_probe_dns_parse(malformed+1,a,0x1234,"probe.test",28,
			(uint32_t[4]){0},got_a)==EACCES,"reject a documentation IPv6 address at an odd offset");
		a=dns_answer(malformed,raw_query,28,0,true,htonl(0x08080808));
		test_check(&r,netd_probe_dns_parse(malformed,a,0x1234,
			"probe.test",28,(uint32_t[4]){0},(uint32_t[4]){0})==EPROTO,
			"reject an A answer when AAAA was queried");
	}
	{
		unsigned char multi[NETD_VALIDATE_PACKET_MAX],q[NETD_VALIDATE_PACKET_MAX];
		size_t qlen=0,off=0;
		test_check(&r,!netd_probe_dns_build("probe.test",0x1234,q,
			sizeof(q),&qlen),"build a multi-answer query");
		memcpy(multi,q,qlen);off=qlen;
		multi[2]=0x81;multi[3]=0;multi[7]=2;
		for(unsigned i=0;i<2;i++){
			multi[off++]=0xc0;multi[off++]=0x0c;multi[off++]=0;
			multi[off++]=1;multi[off++]=0;multi[off++]=1;
			multi[off++]=0;multi[off++]=0;multi[off++]=0;
			multi[off++]=60;multi[off++]=0;multi[off++]=4;
			memcpy(multi+off,"\x08\x08\x08\x08",4);off+=4;
		}
		test_check(&r,netd_probe_dns_parse(multi,off,0x1234,"probe.test",1,
			(uint32_t[4]){0},(uint32_t[4]){0})==0,
			"accept two A answers while advancing every RDATA cursor");
		multi[7]=1;multi[11]=1;
		test_check(&r,!netd_probe_dns_parse(multi,off,0x1234,"probe.test",1,
			(uint32_t[4]){0},(uint32_t[4]){0}),"advance from an A answer into additional data");
	}
	return (int)r.failed;
}

static int udp_dns_stub_port(uint32_t host,uint16_t port){
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr.s_addr=htonl(host),
		.sin_port=htons(port),
	};
	int one=1,fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	if(fd<0)return -1;
	setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
	if(bind(fd,(struct sockaddr*)&address,sizeof(address))<0){
		close(fd);
		return -1;
	}
	return fd;
}

static int udp_dns_stub_port_any(uint32_t host,uint16_t*port){
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr.s_addr=htonl(host),
		.sin_port=0,
	};
	socklen_t length=sizeof(address);
	int one=1,fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	if(fd<0)return -1;
	setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
	if(bind(fd,(struct sockaddr*)&address,length)<0||
	   getsockname(fd,(struct sockaddr*)&address,&length)<0){
		close(fd);return -1;
	}
	*port=ntohs(address.sin_port);
	return fd;
}

static int tcp_stub(uint16_t*port){
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_addr.s_addr=htonl(INADDR_LOOPBACK),
		.sin_port=0,
	};
	socklen_t length=sizeof(address);
	int one=1,fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
	if(fd<0)return -1;
	setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
	if(bind(fd,(struct sockaddr*)&address,length)<0||
	   listen(fd,4)<0||getsockname(fd,(struct sockaddr*)&address,
	   &length)<0){
		close(fd);
		return -1;
	}
	*port=ntohs(address.sin_port);
	return fd;
}

static void test_netd_setup(netd*n,const char*url,int timeout_ms){
	cJSON*validation;
	netd_connection*c;
	netd_link*link;
	memset(n,0,sizeof(*n));
	n->bus=-1;
	if(netd_config_default(&n->config)){
		fprintf(stderr,"validate selftest: default config failed\n");
		exit(2);
	}
	n->bus=-1;
	validation=cJSON_GetObjectItemCaseSensitive(n->config,"validation");
	cJSON_ReplaceItemInObjectCaseSensitive(validation,"enabled",
		cJSON_CreateBool(true));
	cJSON_ReplaceItemInObjectCaseSensitive(validation,"http_url",
		cJSON_CreateString(url));
	cJSON_ReplaceItemInObjectCaseSensitive(validation,"timeout_ms",
		cJSON_CreateNumber(timeout_ms));
	cJSON_ReplaceItemInObjectCaseSensitive(validation,"retry_ms",
		cJSON_CreateNumber(60000));
	n->nconnections=1;
	c=&n->connections[0];
	strlcpy(c->id,"c00000001",sizeof(c->id));
	strlcpy(c->link,"l1_1",sizeof(c->link));
	strlcpy(c->state,"connected",sizeof(c->state));
	c->default4=true;
	c->lease=cJSON_Parse("{\"dns\":[\"127.0.0.1\"]}");
	if(!c->lease){
		fprintf(stderr,"validate selftest: DNS lease setup failed\n");
		exit(2);
	}
	c->state_prop=c->events=c->operation_prop=-1;
	n->nlinks=1;
	link=&n->links[0];
	strlcpy(link->id,c->link,sizeof(link->id));
	strlcpy(link->name,"lo",sizeof(link->name));
	netd_validate_init(n);
}

static void test_netd_teardown(netd*n){
	netd_validate_config_reset(n);
	for(size_t i=0;i<n->nconnections;i++)
		cJSON_Delete(n->connections[i].lease);
	for(size_t i=0;i<n->nlinks;i++){
		cJSON_Delete(n->links[i].addresses);
		cJSON_Delete(n->links[i].routes);
	}
	if(n->bus>=0){
		(void)ipcbus_destroy(n->bus);
		n->bus=-1;
	}
	cJSON_Delete(n->config);
	n->config=NULL;
}

static bool terminal_state(netd*n){
	const char*state=n->connections[0].validation;
	return n->validator.fd<0&&*state&&
		(!strcmp(state,"validated")||!strcmp(state,"captive")||
		 !strcmp(state,"partial")||!strcmp(state,"no-network"));
}

struct http_stub{
	const char*reply;
	size_t reply_len;
	bool silent;
	int client;
};

static void serve_http_stub(struct http_stub*stub){
	char request[512];
	ssize_t got;
	if(!stub||stub->client<0)return;
	got=recv(stub->client,request,sizeof(request),MSG_DONTWAIT);
	if(got<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return;
	if(got<=0||!stub->reply)return;
	(void)send(stub->client,stub->reply,
		stub->reply_len?:strlen(stub->reply),
		MSG_DONTWAIT|MSG_NOSIGNAL);
	if(!stub->silent){
		close(stub->client);
		stub->client=-1;
	}
}

enum dns_mode{DNS_NONE,DNS_NX,DNS_PUBLIC,DNS_V4_ONLY,DNS_SILENT,DNS_PRIVATE,DNS_MIXED};
struct probe_dns{
	int fd;
	enum dns_mode mode;
	unsigned a,aaaa,bad;
};

static void serve_probe_dns(struct probe_dns*d){
	unsigned char query[512],expected[512],reply[512];
	struct sockaddr_in peer;
	socklen_t peer_len=sizeof(peer);
	ssize_t got=recvfrom(d->fd,query,sizeof(query),MSG_DONTWAIT,
		(struct sockaddr*)&peer,&peer_len);
	if(got<0)return;
	size_t len=0,reply_len;
	const char*host=d->mode==DNS_NX?"probe.test":"portal.test";
	if(got<12||netd_probe_dns_build(host,(uint16_t)((query[0]<<8)|query[1]),
	   expected,sizeof(expected),&len)||(size_t)got!=len){
		d->bad++;
		return;
	}
	unsigned type=query[len-3];
	if(type!=1&&type!=28){d->bad++;return;}
	expected[len-3]=(unsigned char)type;
	if(memcmp(expected,query,len)){d->bad++;return;}
	if(type==1)d->a++;
	else d->aaaa++;
	if(d->mode==DNS_SILENT)return;
	if(d->mode==DNS_NX||type==1||d->mode==DNS_V4_ONLY)
		reply_len=dns_answer(reply,query,len,d->mode==DNS_NX?3:0,
			d->mode!=DNS_NX&&type==1,
			htonl(d->mode==DNS_PRIVATE?0x0a000001:0x08080808));
	else{
		unsigned char ipv6[16]={0x20,0x01,0x48,0x60};
		if(d->mode==DNS_MIXED)ipv6[0]=0xfc;
		reply_len=dns_answer_aaaa(reply,query,len,ipv6);
	}
	if(sendto(d->fd,reply,reply_len,0,(struct sockaddr*)&peer,peer_len)!=(ssize_t)reply_len)
		d->bad++;
}

static void pump(netd*n,int http_fd,struct http_stub*stub,struct probe_dns*d){
	netd_validate_tick(n);
	for(unsigned loop=0;loop<TEST_LOOPS&&!terminal_state(n);loop++){
		struct pollfd fds[3]={{.fd=-1},{.fd=d?d->fd:-1,.events=POLLIN},
			{.fd=http_fd,.events=POLLIN}};
		serve_http_stub(stub);
		fds[0].fd=netd_validate_poll_fd(n,&fds[0].events);
		if(poll(fds,3,netd_validate_poll_timeout(n,20))<0)continue;
		if(fds[1].revents&POLLIN)serve_probe_dns(d);
		if((fds[2].revents&POLLIN)&&stub&&stub->client<0){
			stub->client=accept4(http_fd,NULL,NULL,SOCK_CLOEXEC|SOCK_NONBLOCK);
			serve_http_stub(stub);
		}
		netd_validate_wake(n,fds[0].fd,fds[0].revents);
	}
	if(stub&&stub->client>=0)close(stub->client);
}

static void run_probe_case(struct test_result*r,const char*name,
	const char*response,size_t body,enum dns_mode mode,const char*expected){
	static netd n;
	static char large[NETD_VALIDATE_HEADER_MAX+3072];
	uint16_t port=0,dns_port=0;
	int http_fd=mode==DNS_NX?-1:tcp_stub(&port);
	char url[128],lease[128];
	struct probe_dns dns={.fd=-1,.mode=mode};
	struct http_stub stub={.reply=response,.silent=body||!response,.client=-1};
	if(body){
		size_t size=strlen(response);
		memcpy(large,response,size);
		memset(large+size,'x',body);
		stub.reply_len=size+body;
		stub.reply=large;
	}
	if(mode!=DNS_NONE)dns.fd=udp_dns_stub_port_any(INADDR_LOOPBACK,&dns_port);
	test_check(r,(http_fd>=0||mode==DNS_NX)&&(dns.fd>=0||mode==DNS_NONE),
		"bind the required local probe fixtures");
	if((http_fd<0&&mode!=DNS_NX)||(dns.fd<0&&mode!=DNS_NONE))goto done;
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/generate_204",port);
	test_netd_setup(&n,mode==DNS_NX?"http://probe.test/probe":url,500);
	if(dns.fd>=0){
		snprintf(lease,sizeof(lease),"{\"dns\":[{\"address\":\"127.0.0.1\",\"port\":%u}]}",dns_port);
		cJSON_Delete(n.connections[0].lease);
		n.connections[0].lease=cJSON_Parse(lease);
	}
	pump(&n,http_fd,&stub,&dns);
	char detail[160];
	snprintf(detail,sizeof(detail),"%s (%s, queries A=%u AAAA=%u invalid=%u)",
		name,n.connections[0].validation,dns.a,dns.aaaa,dns.bad);
	bool both=mode==DNS_PUBLIC||mode==DNS_V4_ONLY||mode==DNS_MIXED;
	test_check(r,!strcmp(n.connections[0].validation,expected)&&!dns.bad&&
		dns.a==(unsigned)(mode!=DNS_NONE)&&dns.aaaa==(unsigned)both,detail);
	if(!response&&mode==DNS_NONE)
		test_check(r,n.validator.fd<0&&n.validator.deadline==n.validator.finish_ms&&
			net_now_ms()>=n.validator.finish_ms,
			"expire silent HTTP at the original probe deadline without a timer tick");
	test_netd_teardown(&n);
done:
	if(dns.fd>=0)close(dns.fd);
	if(http_fd>=0)close(http_fd);
}

static int test_probes(void){
	struct test_result r={0};
	const char*redirect="HTTP/1.1 302 Found\r\nLocation: http://portal.test/sign-in\r\n\r\n";
	const char*empty="HTTP/1.1 204 No Content\r\n\r\n";
	run_probe_case(&r,"validate a local 204","HTTP/1.1 204 No Content\r\nContent-Length: 0\r\n\r\n",0,DNS_NONE,"validated");
	run_probe_case(&r,"validate a 204 without fields",empty,0,DNS_NONE,"validated");
	run_probe_case(&r,"validate a 204 with body bytes",empty,12,DNS_NONE,"validated");
	run_probe_case(&r,"validate a 204 with a large body",empty,3072,DNS_NONE,"validated");
	run_probe_case(&r,"resolve a captive portal on the owner",redirect,0,DNS_PUBLIC,"captive");
	run_probe_case(&r,"accept a public A with empty AAAA",redirect,12,DNS_V4_ONLY,"captive");
	run_probe_case(&r,"detect a captive redirect with a large body",redirect,3072,DNS_PUBLIC,"captive");
	run_probe_case(&r,"require a portal DNS response",redirect,0,DNS_SILENT,"partial");
	run_probe_case(&r,"reject a private A",redirect,0,DNS_PRIVATE,"partial");
	run_probe_case(&r,"reject public A mixed with private AAAA",redirect,0,DNS_MIXED,"partial");
	run_probe_case(&r,"never publish an internal redirect","HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1/login\r\n\r\n",0,DNS_NONE,"partial");
	run_probe_case(&r,"report a DNS failure",NULL,0,DNS_NX,"no-network");
	run_probe_case(&r,"treat an invalid HTTP reply as partial","GARBAGE DATA\r\n\r\n",0,DNS_NONE,"partial");
	run_probe_case(&r,"expire a silent HTTP server",NULL,0,DNS_NONE,"partial");
	return (int)r.failed;
}

static int test_numeric_probe(void){
	struct test_result r={0};
	static netd n;
	uint16_t port=0;
	int http_fd=tcp_stub(&port);
	char url[128];
	struct http_stub stub={
		.reply="HTTP/1.1 204 No Content\r\nContent-Length: 0\r\n\r\n",
		.client=-1,
	};
	if(http_fd<0)return 1;
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/generate_204",port);
	test_netd_setup(&n,url,500);
	netd_connection*c=&n.connections[0];
	netd_link*link=&n.links[0];
	strlcpy(c->profile,"p1",sizeof(c->profile));
	n.nprofiles=1;
	strlcpy(n.profiles[0].id,"p1",sizeof(n.profiles[0].id));
	n.profiles[0].value=cJSON_Parse("{\"network\":{}}");
	link->present=link->admin_up=link->carrier=true;
	link->kernel.ifindex=1;
	link->addresses=cJSON_Parse("[{\"family\":4,\"address\":\"127.0.0.1\"},"
		"{\"family\":6,\"address\":\"2001:db8::2\"}]");
	link->routes=cJSON_Parse("[{\"family\":4,\"destination\":\"0.0.0.0/0\",\"gateway\":\"127.0.0.1\"}]");
	if(!n.profiles[0].value||!link->addresses||!link->routes){
		test_check(&r,false,"allocate numeric probe route fixtures");
		goto done;
	}
	(void)netd_route_policy(&n);
	pump(&n,http_fd,&stub,NULL);
	test_check(&r,!strcmp(n.connections[0].validation,"validated")&&
		n.connections[0].validated_ms>0,
		"validate a numeric probe url without a dns query");
	uint64_t generation=c->generation,due=c->validate_due_ms;
	struct pollfd listener={.fd=http_fd,.events=POLLIN};
	bool stable=true;
	for(unsigned i=0;i<4;i++){
		if(!(i&1))cJSON_AddItemToArray(link->routes,cJSON_Parse("{\"family\":6,\"destination\":\"::/0\"}"));
		else cJSON_DeleteItemFromArray(link->routes,1);
		(void)netd_route_policy(&n);
		netd_validate_tick(&n);
		stable&=c->default4&&c->default6==!(i&1)&&c->generation==generation&&
			c->validate_due_ms==due&&n.validator.fd<0&&poll(&listener,1,0)==0;
	}
	test_check(&r,stable,"IPv6 default churn preserves IPv4 success and sends no new traffic");
	link->carrier=false;
	(void)netd_route_policy(&n);
	link->carrier=true;
	(void)netd_route_policy(&n);
	netd_validate_tick(&n);
	test_check(&r,c->generation!=generation&&n.validator.fd<0&&poll(&listener,1,0)==0,
		"losing and regaining IPv4 ownership cannot bypass the probe interval");
done:
	cJSON_Delete(n.profiles[0].value);
	test_netd_teardown(&n);
	close(http_fd);
	return (int)r.failed;
}

static int test_probe_socket_binds_link(void){
	struct test_result r={0};
	static netd n;
	char bound[IFNAMSIZ]={0};
	socklen_t length=sizeof(bound);
	uint16_t port=0;
	int http_fd=tcp_stub(&port);
	char url[128];
	if(http_fd<0)return 1;
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/generate_204",port);
	test_netd_setup(&n,url,5000);
	netd_validate_tick(&n);
	test_check(&r,n.validator.fd>=0&&
		!getsockopt(n.validator.fd,SOL_SOCKET,SO_BINDTODEVICE,bound,&length)&&
		!strcmp(bound,"lo"),"bind validation probes to the connection link");
	netd_validate_connection_reset(&n,&n.connections[0]);
	test_netd_teardown(&n);
	close(http_fd);
	return (int)r.failed;
}

static int test_dns_probe_uses_connection_resolver(void){
	struct test_result r={0};
	static netd n;
	struct sockaddr_in peer={0};
	socklen_t length=sizeof(peer);
	char bound[IFNAMSIZ]={0};
	socklen_t bound_length=sizeof(bound);
	test_netd_setup(&n,"http://probe.test/probe",5000);
	cJSON_Delete(n.connections[0].lease);
	n.connections[0].lease=cJSON_Parse("{\"dns\":[\"::1\",\"127.0.0.2\"]}");
	netd_validate_config_reset(&n);
	netd_validate_tick(&n);
	test_check(&r,n.validator.fd>=0&&
		!getpeername(n.validator.fd,(struct sockaddr*)&peer,&length)&&
		peer.sin_family==AF_INET&&peer.sin_addr.s_addr==htonl(0x7f000002)&&
		peer.sin_port==htons(53),
		"query the DNS server owned by the validated connection");
	test_check(&r,!getsockopt(n.validator.fd,SOL_SOCKET,SO_BINDTODEVICE,
		bound,&bound_length)&&!strcmp(bound,"lo"),
		"bind the DNS probe to the validated connection link");
	test_netd_teardown(&n);
	test_netd_setup(&n,"http://probe.test/probe",500);
	n.nprofiles=1;
	strlcpy(n.connections[0].profile,"p1",sizeof(n.connections[0].profile));
	strlcpy(n.profiles[0].id,"p1",sizeof(n.profiles[0].id));
	n.profiles[0].value=cJSON_Parse("{\"network\":{\"dhcp\":true,\"dns\":{\"use_dhcp\":false,\"servers\":[\"127.0.0.2\"]}}}");
	cJSON*record=netd_connection_dns(&n,&n.connections[0]);
	cJSON*servers=cJSON_GetObjectItemCaseSensitive(record,"servers");
	test_check(&r,netd_connection_dhcp(&n,&n.connections[0])&&cJSON_GetArraySize(servers)==1&&
		!strcmp(net_json_string(cJSON_GetArrayItem(servers,0),"address",""),"127.0.0.2"),
		"DHCP addressing remains enabled and only the static DNS endpoint is eligible");
	cJSON_Delete(record);
	cJSON_Delete(n.profiles[0].value);
	test_netd_teardown(&n);
	return (int)r.failed;
}

static int test_silent_resolver_failover(void){
	static netd network;
	struct test_result result={0};
	unsigned char query[NETD_VALIDATE_PACKET_MAX],answer[NETD_VALIDATE_PACKET_MAX];
	struct sockaddr_in peer;
	socklen_t peer_len=sizeof(peer);
	int silent=udp_dns_stub_port(INADDR_LOOPBACK,15353);
	int backup=udp_dns_stub_port(INADDR_LOOPBACK,15354);
	test_check(&result,silent>=0,"bind the silent DNS resolver fixture");
	test_check(&result,backup>=0,"bind the backup DNS resolver fixture");
	if(silent<0||backup<0)goto done;
	test_netd_setup(&network,"http://probe.test/probe",500);
	cJSON_Delete(network.connections[0].lease);
	network.connections[0].lease=cJSON_Parse(
		"{\"dns\":[\"::1\",{\"address\":\"127.0.0.1\",\"port\":15353},"
		"{\"address\":\"127.0.0.1\",\"port\":15354}]}");
	netd_validate_tick(&network);
	struct pollfd first={.fd=silent,.events=POLLIN};
	test_check(&result,poll(&first,1,500)==1&&
		recv(silent,query,sizeof(query),MSG_DONTWAIT)>0,
		"send the initial query to the silent primary resolver");
	struct pollfd second={.fd=backup,.events=POLLIN};
	ssize_t received=-1;
	uint64_t end=network.validator.finish_ms;
	struct pollfd probe={.fd=network.validator.fd,.events=POLLIN};
	if(probe.fd>=0&&poll(&probe,1,netd_validate_poll_timeout(&network,1000))>=0){
		netd_validate_wake(&network,probe.fd,probe.revents);
	}
	if(poll(&second,1,30)==1){
		received=recvfrom(backup,query,sizeof(query),MSG_DONTWAIT,
			(struct sockaddr*)&peer,&peer_len);
	}
	test_check(&result,received>0&&net_now_ms()<end&&poll(&first,1,0)==0,
		"one deadline wake skips IPv6 and queries backup without repeating the silent primary");
	if(received>0&&(size_t)received<=sizeof(answer)-16){
		size_t size=dns_answer(answer,query,(size_t)received,0,true,htonl(0x08080808));
		struct pollfd response={.fd=network.validator.fd,.events=POLLIN};
		if(size&&sendto(backup,answer,size,0,(struct sockaddr*)&peer,peer_len)==(ssize_t)size&&
		   poll(&response,1,500)==1)netd_validate_dispatch(&network);
	}
	if(network.validator.fd>=0&&network.validator.dns_ok)
		test_check(&result,network.validator.deadline==end,"DNS failover never extends the HTTP deadline");
	test_check(&result,network.validator.dns_ok&&network.validator.address==htonl(0x08080808),
		"accept the backup resolver's A answer for the HTTP probe");
	test_netd_teardown(&network);
done:
	if(silent>=0)close(silent);
	if(backup>=0)close(backup);
	return (int)result.failed;
}

static int test_ipv4_ipv6_connection_selection(void){
	struct test_result r={0};
	static netd n;
	netd_connection*ethernet,*wifi;
	cJSON*root=NULL,*value;
	struct http_stub stub={
		.reply="HTTP/1.1 204 No Content\r\n\r\n",.client=-1,
	};
	uint16_t port=0;
	int http_fd=tcp_stub(&port);
	char url[128];
	if(http_fd<0)return 1;
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/generate_204",port);
	test_netd_setup(&n,url,5000);
	ethernet=&n.connections[0];
	n.nconnections=2;
	wifi=&n.connections[1];
	strlcpy(wifi->id,"c00000002",sizeof(wifi->id));
	strlcpy(wifi->link,"l2_2",sizeof(wifi->link));
	strlcpy(wifi->state,"connected",sizeof(wifi->state));
	wifi->default6=true;
	wifi->state_prop=wifi->events=wifi->operation_prop=-1;
	netd_validate_init(&n);
	n.validate_next=1;
	netd_validate_tick(&n);
	test_check(&r,!strcmp(ethernet->validation,"validating")&&
		!strcmp(wifi->validation,"unvalidated"),
		"probe only an IPv4 default connection before IPv6 support");
	pump(&n,http_fd,&stub,NULL);
	test_check(&r,!strcmp(ethernet->validation,"validated")&&
		!strcmp(wifi->validation,"unvalidated"),
		"attribute IPv4 validation only to the IPv4 connection");
	root=netd_root_state_json(&n);
	value=cJSON_GetObjectItemCaseSensitive(root,"validated4");
	test_check(&r,cJSON_IsTrue(value),"publish IPv4 validation");
	value=cJSON_GetObjectItemCaseSensitive(root,"validated6");
	test_check(&r,cJSON_IsFalse(value),
		"never derive IPv6 validation from an IPv4 probe");
	cJSON_Delete(root);
	wifi->default6=false;
	ethernet->default6=true;
	root=netd_root_state_json(&n);
	test_check(&r,cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root,"validated4"))&&
		cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root,"validated6")),
		"a successful IPv4 probe on a dual-stack link leaves IPv6 unvalidated");
	cJSON_Delete(root);
	ethernet->default4=false;
	netd_validate_tick(&n);
	test_check(&r,!strcmp(ethernet->validation,"unvalidated")&&n.validator.fd<0,
		"drop IPv4 validation when a connection loses its default IPv4 route");
	test_netd_teardown(&n);
	close(http_fd);
	return (int)r.failed;
}

static int test_reset(void){
	struct test_result r={0};
	static netd n;
	uint16_t port=0;
	int http_fd=tcp_stub(&port);
	char url[128];
	netd_connection*c;
	if(http_fd<0)return 1;
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/generate_204",port);
	test_netd_setup(&n,url,5000);
	c=&n.connections[0];
	netd_validate_tick(&n);
	test_check(&r,!strcmp(c->validation,"validating")&&n.validator.fd>=0,
		"start a validation probe");
	netd_validate_connection_reset(&n,c);
	test_check(&r,!strcmp(c->validation,"unvalidated")&&
		n.validator.fd<0&&!c->validate_due_ms,
		"reset validation state and close the probe socket");
	test_netd_teardown(&n);
	close(http_fd);
	return (int)r.failed;
}

static int test_session_reset(void){
	struct test_result r={0};
	static netd n;
	netd_connection*c;
	netd_profile profile={.id="p1"};
	netd_link link={.id="l1_1"};
	uint16_t port=0;
	int http_fd=tcp_stub(&port);
	char url[128];
	uint64_t old_generation;
	if(http_fd<0)return 1;
	snprintf(url,sizeof(url),"http://127.0.0.1:%u/generate_204",port);
	test_netd_setup(&n,url,5000);
	c=&n.connections[0];
	strlcpy(c->profile,profile.id,sizeof(c->profile));
	strlcpy(c->link,link.id,sizeof(c->link));
	strlcpy(c->validation,"validated",sizeof(c->validation));
	strlcpy(c->portal_url,"http://old.example/login",sizeof(c->portal_url));
	c->validate_due_ms=net_now_ms()+86400000;
	old_generation=c->generation;
	netd_stop_connection(&n,c,false,NULL,0);
	test_check(&r,!strcmp(c->validation,"unvalidated")&&!c->portal_url[0]&&
		!c->validate_due_ms&&c->generation>old_generation,
		"stop invalidates validation for a new connection session");
	strlcpy(c->portal_url,"http://portal.example/login",
		sizeof(c->portal_url));
	{
		cJSON*state=netd_connection_state_json(&n,c);
		test_check(&r,state&&
			!cJSON_GetObjectItemCaseSensitive(state,"portal_url"),
			"do not publish raw attacker-controlled portal locations");
		cJSON_Delete(state);
	}
	n.nprofiles=1;
	strlcpy(n.profiles[0].id,profile.id,sizeof(n.profiles[0].id));
	n.profiles[0].value=cJSON_CreateObject();
	cJSON_AddItemToObject(n.profiles[0].value,"network",cJSON_CreateObject());
	n.profiles[0].summary_prop=n.profiles[0].events=-1;
	old_generation=c->generation;
	netd_start_connection(&n,&n.profiles[0],&n.links[0],true,NULL,0);
	test_check(&r,!strcmp(c->state,"configuring")&&
		!strcmp(c->validation,"unvalidated")&&c->generation>old_generation,
		"reuse a disconnected slot with a fresh validation generation");
	test_netd_setup(&n,url,5000);
	c=&n.connections[0];
	netd_validate_tick(&n);
	old_generation=c->generation;
	netd_validate_connection_reset(&n,c);
	c->generation=old_generation-1;
	netd_validate_dispatch(&n);
	test_check(&r,!strcmp(c->validation,"unvalidated")&&n.validator.fd<0,
		"discard an in-flight probe from an older session generation");
	test_netd_setup(&n,url,5000);
	c=&n.connections[0];
	old_generation=c->generation;
	cJSON_Delete(c->lease);
	c->lease=cJSON_Parse("{\"dns\":[\"127.0.0.1\"],\"id\":2}");
	n.links[0].addresses=cJSON_Parse("[]");
	n.links[0].routes=cJSON_Parse("[]");
	netd_validate_network_changed(&n,c);
	test_check(&r,c->generation>old_generation,
		"a lease change invalidates an existing validation generation");
	old_generation=c->generation;
	cJSON_Delete(n.links[0].routes);
	n.links[0].routes=cJSON_Parse(
		"[{\"family\":4,\"destination\":\"0.0.0.0/0\","
		"\"gateway\":\"127.0.0.1\"}]");
	netd_validate_network_changed(&n,c);
	test_check(&r,c->generation>old_generation,
		"a route change invalidates an existing validation generation");
	test_netd_teardown(&n);
	close(http_fd);
	return (int)r.failed;
}

static int test_deadline_schedule(void){
	struct test_result r={0};
	static netd n;
	memset(&n,0,sizeof(n));
	n.validator.fd=-1;
	test_check(&r,netd_validate_poll_timeout(&n,1000)==1000,
		"keep an ordinary poll timeout without a probe");
	n.validator.fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	n.validator.deadline=net_now_ms()+500;
	test_check(&r,n.validator.fd>=0&&
		netd_validate_poll_timeout(&n,1000)<=500,
		"wake poll at the active probe deadline");
	if(n.validator.fd>=0)close(n.validator.fd);
	return (int)r.failed;
}

static int test_immediate_connect_cleanup(void){
	struct test_result r={0};
	static netd n;
	char error[256]="";
	int before=-1,after=-1;
	cJSON*config=NULL;
	test_check(&r,!netd_config_default(&config)&&
		!netd_config_validate(NULL,config,error,sizeof(error)),
		"accept the default validation configuration");
	cJSON_ReplaceItemInObjectCaseSensitive(
		cJSON_GetObjectItemCaseSensitive(config,"validation"),
		"http_url",cJSON_CreateString("http://255.255.255.255/probe"));
	test_check(&r,!netd_config_validate(NULL,config,error,sizeof(error)),
		"accept the immediate-connect fixture URL");
	test_netd_setup(&n,"http://255.255.255.255/probe",500);
	strlcpy(n.connections[0].validation,"validated",sizeof(n.connections[0].validation));
	n.connections[0].validated_ms=1;
	strlcpy(n.connections[0].portal_url,"http://stale.example",
		sizeof(n.connections[0].portal_url));
	before=open_fd_count();
	netd_validate_tick(&n);
	test_check(&r,n.validator.fd<0,
		"fail the immediate-connect probe");
	test_check(&r,!strcmp(n.connections[0].validation,"no-network")&&
		!n.connections[0].validated_ms&&!n.connections[0].portal_url[0],
		"clear stale validation metadata when probe startup fails");
	after=open_fd_count();
	test_check(&r,n.validator.fd<0&&after==before,
		"close immediately failed probe without leaking a fd");
	test_netd_teardown(&n);
	cJSON_Delete(config);
	return (int)r.failed;
}

static int test_dns_socket_cleanup(void){
	struct test_result r={0};
	static netd n;
	int before=-1,after=-1;
	test_netd_setup(&n,"http://probe.test/probe",500);
	before=open_fd_count();
	netd_validate_tick(&n);
	test_check(&r,n.validator.fd>=0&&n.validator.fd_valid&&n.validator.active,
		"track ownership for a DNS probe socket");
	netd_validate_stop(&n);
	after=open_fd_count();
	test_check(&r,n.validator.fd<0&&after==before,
		"close a DNS probe socket on stop and every failure path");
#ifdef CONFIG_SELFTEST
	netd_validate_test_fail_dns_socket(&n,false);
	netd_validate_test_fail_dns_socket(&n,true);
	before=open_fd_count();
	netd_validate_tick(&n);
	after=open_fd_count();
	test_check(&r,n.validator.fd<0&&after==before,
		"close a DNS probe socket after a post-socket failure");
	netd_validate_test_fail_dns_socket(&n,false);
#endif
	test_netd_teardown(&n);
	return (int)r.failed;
}

static int test_lifecycle(void){
	struct test_result r={0};
	static netd n;
	int saved_fd=dup(0),low_fd;
	memset(&n,0,sizeof(n));
	low_fd=dup(saved_fd);
	test_check(&r,low_fd>=0,
		"reserve a real fd 0 for the lifecycle regression");
	if(low_fd>=0)close(low_fd);
	n.validator.fd=0;
	n.validator.fd_valid=false;
	n.nconnections=1;
	strlcpy(n.connections[0].validation,"validating",
		sizeof(n.connections[0].validation));
	netd_validate_config_reset(&n);
	test_check(&r,n.validator.fd<0&&fcntl(0,F_GETFD)>=0,
		"preserve an uninitialized fd 0 during reset");
	close(saved_fd);
	saved_fd=dup(0);
	n.validator.fd=0;
	n.validator.fd_valid=false;
	n.validator.active=true;
	strlcpy(n.connections[0].validation,"validating",
		sizeof(n.connections[0].validation));
	netd_validate_config_reset(&n);
	test_check(&r,n.validator.fd<0&&fcntl(0,F_GETFD)>=0,
		"preserve a real fd 0 with validator ownership active");
	netd_validate_init(&n);
	test_check(&r,n.validator.fd<0,
		"initialize validator with no active probe");
	n.validator.fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
	n.validator.active=n.validator.fd>=0;
	n.validator.fd_valid=n.validator.active;
	test_check(&r,n.validator.active,
		"lifecycle tracks an active probe socket");
	netd_validate_stop(&n);
	test_check(&r,n.validator.fd<0&&!strcmp(n.connections[0].validation,
		"unvalidated"),"stop cancels an active probe");
	if(saved_fd>=0)close(saved_fd);
	return (int)r.failed;
}

static int test_config_validation(void){
	struct test_result r={0};
	cJSON*config=NULL;
	char error[256]="";
	test_check(&r,!netd_config_default(&config)&&
		!netd_config_validate(NULL,config,error,sizeof(error)),
		"accept the default validation configuration");
	cJSON_ReplaceItemInObjectCaseSensitive(
		cJSON_GetObjectItemCaseSensitive(config,"validation"),
		"http_url",cJSON_CreateString("ftp://example.com/probe"));
	test_check(&r,!!netd_config_validate(NULL,config,error,sizeof(error)),
		"reject a non-http probe url");
	cJSON_ReplaceItemInObjectCaseSensitive(
		cJSON_GetObjectItemCaseSensitive(config,"validation"),
		"http_url",cJSON_CreateString("http://example.com./probe"));
	test_check(&r,!!netd_config_validate(NULL,config,error,sizeof(error)),
		"reject a trailing-dot probe hostname in config");
	cJSON_ReplaceItemInObjectCaseSensitive(
		cJSON_GetObjectItemCaseSensitive(config,"validation"),
		"http_url",cJSON_CreateString("http://a..b/probe"));
	test_check(&r,!!netd_config_validate(NULL,config,error,sizeof(error)),
		"reject an empty DNS label in config");
	cJSON_ReplaceItemInObjectCaseSensitive(
		cJSON_GetObjectItemCaseSensitive(config,"validation"),
		"http_url",cJSON_CreateString("http://.example/probe"));
	test_check(&r,!!netd_config_validate(NULL,config,error,sizeof(error)),
		"reject a leading DNS dot in config");
	{
		char label_url[96];
		char label[65];
		memset(label,'a',sizeof(label)-1);
		label[sizeof(label)-1]=0;
		snprintf(label_url,sizeof(label_url),"http://%s/probe",label);
		cJSON_ReplaceItemInObjectCaseSensitive(
			cJSON_GetObjectItemCaseSensitive(config,"validation"),
			"http_url",cJSON_CreateString(label_url));
		test_check(&r,!!netd_config_validate(NULL,config,error,sizeof(error)),
			"reject an overlong DNS label in config");
	}
	cJSON_Delete(config);
	return (int)r.failed;
}

static int test_redirect_policy(void){
	struct test_result r={0};
	uint32_t private6[4]={0,0,0,0};
	uint32_t public6[4]={0,0,0,0};
	uint32_t loopback6[4]={0,0,0,0};
	memcpy(private6,"\xfc\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01",16);
	memcpy(public6,"\x20\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01",16);
	loopback6[3]=htonl(1);
	test_check(&r,netd_probe_redirect_allowed("http://portal.test/login"),
		"accept only syntactically public portal candidates");
	test_check(&r,!netd_probe_redirect_resolved("http://portal.test/login",0,
		NULL),"fail closed without a resolved answer");
	test_check(&r,!netd_probe_redirect_resolved("http://internal.test/login",
		htonl(0x0a000001),NULL)&&
		!netd_probe_redirect_resolved("http://portal.test/login",
		htonl(0x08080808),private6)&&
		!netd_probe_redirect_resolved("http://portal.test/login",
		htonl(0x08080808),loopback6)&&
		netd_probe_redirect_resolved("http://portal.test/login",
		htonl(0x08080808),public6),
		"reject every resolved private A or AAAA answer");
	test_check(&r,!netd_probe_redirect_allowed("http://127.1/login"),
		"reject non-canonical numeric hosts");
	test_check(&r,!netd_probe_redirect_allowed("http://gw.local/login"),
		"reject local portal names");
	test_check(&r,!netd_probe_redirect_allowed(
		"http://127.0.0.1/login")&&
		!netd_probe_redirect_allowed("http://10.0.0.1/login")&&
		!netd_probe_redirect_allowed("http://192.168.1.1/login")&&
		!netd_probe_redirect_allowed("http://224.0.0.1/login")&&
		!netd_probe_redirect_allowed("http://255.255.255.255/login"),
		"reject loopback, private, multicast and broadcast targets");
	test_check(&r,!netd_probe_redirect_allowed("http://0.0.0.1/login")&&
		!netd_probe_redirect_allowed("http://100.64.0.1/login")&&
		!netd_probe_redirect_allowed("http://100.127.255.254/login")&&
		!netd_probe_redirect_allowed("http://100.128.0.1/login")&&
		!netd_probe_redirect_allowed("http://192.0.0.1/login")&&
		!netd_probe_redirect_allowed("http://192.0.2.1/login")&&
		!netd_probe_redirect_allowed("http://198.18.0.1/login")&&
		!netd_probe_redirect_allowed("http://198.20.0.1/login")&&
		!netd_probe_redirect_allowed("http://198.51.100.1/login")&&
		!netd_probe_redirect_allowed("http://203.0.113.1/login")&&
		!netd_probe_redirect_allowed("http://240.0.0.1/login"),
		"reject IPv4 special-purpose redirect targets");
	test_check(&r,!netd_probe_redirect_allowed(
		"https://portal.test/login")&&
		!netd_probe_redirect_allowed("ftp://portal.test/login"),
		"do not follow non-HTTP redirect schemes");
	test_check(&r,!netd_probe_redirect_allowed(
		"http://portal.test/login/../admin")&&
		!netd_probe_redirect_allowed(
		"http://portal.test/login?x=/../admin")&&
		!netd_probe_redirect_allowed("http://portal.test:0/login"),
		"reject malformed or unsafe portal targets");
	return (int)r.failed;
}

int test_validate(void){
	unsigned failed=0;
	failed+=(unsigned)test_url_parse();
	failed+=(unsigned)test_http_parse();
	failed+=(unsigned)test_validate_dns_wire();
	failed+=(unsigned)test_config_validation();
	failed+=(unsigned)test_redirect_policy();
	failed+=(unsigned)test_probes();
	failed+=(unsigned)test_numeric_probe();
	failed+=(unsigned)test_probe_socket_binds_link();
	failed+=(unsigned)test_dns_probe_uses_connection_resolver();
	failed+=(unsigned)test_silent_resolver_failover();
	failed+=(unsigned)test_ipv4_ipv6_connection_selection();
	failed+=(unsigned)test_reset();
	failed+=(unsigned)test_session_reset();
	failed+=(unsigned)test_deadline_schedule();
	failed+=(unsigned)test_immediate_connect_cleanup();
	failed+=(unsigned)test_dns_socket_cleanup();
	failed+=(unsigned)test_lifecycle();
	return (int)failed;
}
