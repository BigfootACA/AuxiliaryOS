/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<netinet/in.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include<sys/socket.h>
#include<sys/time.h>
#include<unistd.h>
#include"../nettools.h"
#include"netd.h"

#define VALIDATE_DNS_PORT 53U
#define VALIDATE_HTTP_PORT 80U
#define VALIDATE_HEADER_LIMIT 32U
#define VALIDATE_LINE_MAX 512U
#define VALIDATE_DNS_MAX 512U
#define VALIDATE_DNS_HEADER 12U
#define VALIDATE_DNS_QCLASS 1U
#define VALIDATE_DNS_QTYPE_A 1U
#define VALIDATE_DNS_QTYPE_AAAA 28U

enum{
	NETD_PROBE_IDLE=0,
	NETD_PROBE_DNS,
	NETD_PROBE_PORTAL_DNS,
	NETD_PROBE_CONNECT,
	NETD_PROBE_SEND,
	NETD_PROBE_RECV,
};

static bool domain_char(unsigned char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||
	       (c>='0'&&c<='9')||c=='-'||c=='.'||c=='_';
}

static bool path_char(unsigned char c){
	return c>=0x21&&c<=0x7e;
}

static const unsigned char*bounded_find(const unsigned char*data,size_t size,
	const unsigned char*needle,size_t needle_size){
	if(needle_size>size)return NULL;
	for(size_t i=0;i+needle_size<=size;i++)
		if(!memcmp(data+i,needle,needle_size))return data+i;
	return NULL;
}

static bool ascii_equal_ci(const void*left,const void*right,size_t length){
	const unsigned char*a=left,*b=right;
	for(size_t i=0;i<length;i++){
		unsigned char ca=a[i],cb=b[i];
		if(ca>='A'&&ca<='Z')ca=(unsigned char)(ca+32);
		if(cb>='A'&&cb<='Z')cb=(unsigned char)(cb+32);
		if(ca!=cb)return false;
	}
	return true;
}

/*
 * Only plain http probe URLs are accepted: the minimal validation subset
 * carries no TLS stack. The host is a domain or a numeric IPv4 address and
 * every component is copied into fixed-size buffers.
 */
int netd_probe_parse_url(const char*text,netd_probe_url*url){
	const char*host,*port_text,*path;
	char host_copy[NETD_VALIDATE_HOST_MAX+1];
	char*end;
	size_t host_len,label_len;
	unsigned long port;
	struct in_addr ipv4;
	if(!text||!url||strlen(text)>NETD_VALIDATE_HOST_MAX+NETD_VALIDATE_PATH_MAX+16)
		return EINVAL;
	memset(url,0,sizeof(*url));
	if(strncmp(text,"http://",7))return EINVAL;
	host=text+7;
	if(strchr(host,'@'))return EINVAL;
	if(strchr(host,'['))return EINVAL;
	path=strchr(host,'/');
	port_text=strchr(host,':');
	if(port_text&&(!path||port_text<path))
		host_len=(size_t)(port_text-host);
	else{
		port_text=NULL;
		host_len=(size_t)((path?:host+strlen(host))-host);
	}
	if(!host_len||host_len>NETD_VALIDATE_HOST_MAX||host[host_len-1]=='.')
		return EINVAL;
	memcpy(host_copy,host,host_len);
	host_copy[host_len]=0;
	for(size_t i=0;i<host_len;i++)
		if(!domain_char((unsigned char)host_copy[i]))return EINVAL;
	if(inet_pton(AF_INET,host_copy,&ipv4)==1)url->numeric=true;
	else{
		const char*label=host_copy;
		while(*label){
			const char*dot=strchr(label,'.');
			label_len=dot?(size_t)(dot-label):strlen(label);
			if(!label_len||label_len>63)return EINVAL;
			label+=label_len;
			if(*label)label++;
		}
	}
	url->port=(uint16_t)VALIDATE_HTTP_PORT;
	if(port_text){
		port=strtoul(port_text+1,&end,10);
		if(end==port_text+1||port<1||port>65535)return EINVAL;
		if(path&&end!=path)return EINVAL;
		if(!path&&*end)return EINVAL;
		url->port=(uint16_t)port;
	}
	strlcpy(url->host,host_copy,sizeof(url->host));
	if(!path){
		strlcpy(url->path,"/",sizeof(url->path));
		return 0;
	}
	if(strlen(path)>NETD_VALIDATE_PATH_MAX)return EINVAL;
	for(const char*at=path;*at;at++)
		if(!path_char((unsigned char)*at))return EINVAL;
	if(!strcmp(path,"/..")||strstr(path,"/../"))return EINVAL;
	strlcpy(url->path,path,sizeof(url->path));
	return 0;
}

/*
 * Parse the header block of an HTTP reply into bounded fields. Only the
 * status line and header names are inspected; the body is never read and
 * Content-Length never drives an allocation. A reply that does not fit the
 * fixed buffer or violates the line grammar is rejected outright.
 */
int netd_probe_parse_http(const void*data,size_t size,netd_probe_http*out){
	const unsigned char*p=data,*end=p+size,*line_end,*terminator;
	if(!data||!out)return EINVAL;
	memset(out,0,sizeof(*out));
	if(size>NETD_VALIDATE_HEADER_MAX)return EMSGSIZE;
	if(size<13||memcmp(p,"HTTP/1.",7)||(p[7]!='0'&&p[7]!='1')||
	   p[8]!=' '||p[9]<'0'||p[9]>'9')return EPROTO;
	{
		unsigned status=0;
		for(size_t i=9;i<12;i++){
			if(p[i]<'0'||p[i]>'9')return EPROTO;
			status=status*10+(unsigned)(p[i]-'0');
		}
		if(p[12]!=' '&&p[12]!='\r')return EPROTO;
		out->status=status;
	}
	line_end=bounded_find(p,(size_t)(end-p),
		(const unsigned char*)"\r\n",2);
	if(!line_end)return EPROTO;
	if(bounded_find(p,(size_t)(line_end-p),
	   (const unsigned char*)"\n",1))return EPROTO;
	terminator=bounded_find(line_end,(size_t)(end-line_end),
		(const unsigned char*)"\r\n\r\n",4);
	if(!terminator)return size==NETD_VALIDATE_HEADER_MAX?EMSGSIZE:EPROTO;
	end=terminator+4;
	p=line_end+2;
	for(unsigned headers=0;p<terminator;headers++){
		const unsigned char*line_end=p,*colon=NULL,*value,*value_end;
		size_t line_len,name_len,value_len;
		while(line_end<terminator&&*line_end!='\r')line_end++;
		if(line_end>terminator||line_end+1>=end||line_end[1]!='\n')
			return EPROTO;
		line_len=(size_t)(line_end-p);
		if(!line_len||line_len>VALIDATE_LINE_MAX||headers>=VALIDATE_HEADER_LIMIT)
			return ENOBUFS;
		for(size_t i=0;i<line_len;i++)if(p[i]==':'){colon=p+i;break;}
		if(!colon)return EPROTO;
		name_len=(size_t)(colon-p);
		if(!name_len||name_len>64)return EPROTO;
		value=colon+1;
		while(value<line_end&&(*value==' '||*value=='\t'))value++;
		value_end=line_end;
		while(value_end>value&&(value_end[-1]==' '||
		   value_end[-1]=='\t'))value_end--;
		value_len=(size_t)(value_end-value);
		if(name_len==8&&ascii_equal_ci(p,"location",8)&&
		   value_len&&!out->has_location){
			if(value_len>=sizeof(out->location))return ENOBUFS;
			for(size_t i=0;i<value_len;i++)
				if(value[i]<' '||value[i]=='\177')return EPROTO;
			memcpy(out->location,value,value_len);
			out->location[value_len]=0;
			out->has_location=true;
		}
		p=line_end+2;
	}
	return 0;
}

static int dns_name_encode(const char*host,unsigned char*out,size_t capacity,
	size_t*used){
	size_t offset=0;
	while(*host){
		const char*dot=strchr(host,'.');
		size_t label=dot?(size_t)(dot-host):strlen(host);
		if(!label||label>63||offset+1+label+1>capacity)return EINVAL;
		out[offset++]=(unsigned char)label;
		memcpy(out+offset,host,label);
		offset+=label;
		if(!dot)break;
		host=dot+1;
		if(!*host)return EINVAL;
	}
	if(offset+5>capacity)return ENOBUFS;
	out[offset++]=0;
	*used=offset;
	return 0;
}

static int dns_build(const char*host,uint16_t id,unsigned type,void*buffer,
	size_t capacity,size_t*length){
	unsigned char*out=buffer;
	size_t name_len=0;
	int r;
	if(!host||!buffer||!length)return EINVAL;
	if(capacity<VALIDATE_DNS_HEADER+2)return ENOBUFS;
	memset(out,0,VALIDATE_DNS_HEADER);
	out[0]=(unsigned char)(id>>8);
	out[1]=(unsigned char)id;
	out[2]=0x01;
	out[4]=0;
	out[5]=1;
	if((r=dns_name_encode(host,out+VALIDATE_DNS_HEADER,
	   capacity-VALIDATE_DNS_HEADER,&name_len)))return r;
	out[VALIDATE_DNS_HEADER+name_len]=0;
	out[VALIDATE_DNS_HEADER+name_len+1]=(unsigned char)type;
	out[VALIDATE_DNS_HEADER+name_len+2]=0;
	out[VALIDATE_DNS_HEADER+name_len+3]=(unsigned char)VALIDATE_DNS_QCLASS;
	*length=VALIDATE_DNS_HEADER+name_len+4;
	return 0;
}

int netd_probe_dns_build(const char*host,uint16_t id,void*buffer,
	size_t capacity,size_t*length){
	return dns_build(host,id,VALIDATE_DNS_QTYPE_A,buffer,capacity,length);
}

static const unsigned char*dns_skip_name(const unsigned char*base,
	const unsigned char*p,const unsigned char*end){
	unsigned steps=0;
	size_t base_size=(size_t)(end-base);
	while(p<end){
		unsigned len;
		if(++steps>127)return NULL;
		len=*p++;
		if(!len)return p;
		if((len&0xc0)==0xc0){
			unsigned target;
			if(p>=end)return NULL;
			target=((unsigned)(len&0x3f)<<8)|*p;
			if(target>=base_size)return NULL;
			return p+1;
		}
		if(len&0xc0||(size_t)(end-p)<len)return NULL;
		p+=len;
	}
	return NULL;
}

static bool private_address(uint32_t address);
static bool public_address(uint32_t address);
static bool public_address6(const unsigned char*address);

static bool dns_name_equal(const unsigned char*base,const unsigned char*name,
	const unsigned char*end,const char*host,size_t host_size){
	const unsigned char*p=name;
	const char*label=host;
	unsigned labels=0,jumps=0;
	if(strlen(host)!=host_size)return false;
	while(*label){
		unsigned char len;
		if(++labels>127)return false;
		if(p>=end)return false;
		len=*p++;
		if(!len)return false;
		if((len&0xc0)==0xc0){
			unsigned target;
			if(p>=end||++jumps>32)return false;
			target=((unsigned)(len&0x3f)<<8)|*p;
			if(target>=(size_t)(end-base))return false;
			p=base+(size_t)target;
			continue;
		}
		if((len&0xc0)||len>63||(size_t)(end-p)<len)return false;
		{
			const char*dot=strchr(label,'.');
			size_t host_len=dot?(size_t)(dot-label):strlen(label);
			if(host_len!=len)return false;
			for(unsigned i=0;i<len;i++){
				unsigned char a=p[i],b=(unsigned char)label[i];
				if(a>='A'&&a<='Z')a=(unsigned char)(a+32);
				if(b>='A'&&b<='Z')b=(unsigned char)(b+32);
				if(a!=b)return false;
			}
			p+=len;
			label+=len;
			if(dot)label++;
			else{
				return p<end&&!*p;
			}
		}
	}
	if(*label||p>=end||*p)return false;
	return true;
}

int netd_probe_dns_parse(const void*data,size_t size,uint16_t id,
	const char*host,unsigned query_type,uint32_t*address4,uint32_t*address6){
	const unsigned char*p,*end;
	const unsigned char*question;
	unsigned questions,answers,rcode,reply_type;
	unsigned authority,additional;
	uint16_t reply_id;
	if(!data||!address4||!address6||!host||!*host||
	   size>VALIDATE_DNS_MAX)return EINVAL;
	p=data;
	end=p+size;
	*address4=0;
	memset(address6,0,16);
	if(size<VALIDATE_DNS_HEADER)return EPROTO;
	if((p[2]&0x7a)||(p[3]&0x40)||(p[3]&0x0f)>5)return EPROTO;
	reply_id=(uint16_t)((p[0]<<8)|p[1]);
	if(reply_id!=id)return EILSEQ;
	if(!(p[2]&0x80))return EPROTO;
	rcode=p[3]&0x0f;
	questions=(unsigned)((p[4]<<8)|p[5]);
	answers=(unsigned)((p[6]<<8)|p[7]);
	authority=(unsigned)((p[8]<<8)|p[9]);
	additional=(unsigned)((p[10]<<8)|p[11]);
	if(questions!=1||answers>64||authority>16||additional>16)
		return EPROTO;
	p+=VALIDATE_DNS_HEADER;
	question=p;
	p=dns_skip_name(data,p,end);
	if(!p||(size_t)(end-p)<4||!dns_name_equal(data,question,end,host,strlen(host))||
	   (query_type!=VALIDATE_DNS_QTYPE_A&&query_type!=VALIDATE_DNS_QTYPE_AAAA)||
	   ((unsigned)((p[0]<<8)|p[1]))!=query_type||p[2]!=0||
	   p[3]!=VALIDATE_DNS_QCLASS)return EPROTO;
	reply_type=query_type;
	p+=4;
	if(rcode)return ENODATA;
	for(unsigned i=0;i<answers;i++){
		unsigned type,class_,rdlen;
		const unsigned char*owner=p;
		bool owner_matches;
		p=dns_skip_name(data,p,end);
		if(!p||(size_t)(end-p)<10)return EPROTO;
		owner_matches=dns_name_equal(data,owner,end,host,strlen(host));
		type=(unsigned)((p[0]<<8)|p[1]);
		class_=(unsigned)((p[2]<<8)|p[3]);
		rdlen=(unsigned)((p[8]<<8)|p[9]);
		p+=10;
		if((size_t)rdlen>(size_t)(end-p))return EPROTO;
		if(type==reply_type&&class_==VALIDATE_DNS_QCLASS){
			if((reply_type==VALIDATE_DNS_QTYPE_A&&rdlen!=4)||
			   (reply_type==VALIDATE_DNS_QTYPE_AAAA&&rdlen!=16))
				return EPROTO;
			if(!owner_matches){
				*address4=0;
				*address6=0;
				return EPROTO;
			}
			if(type==VALIDATE_DNS_QTYPE_A){
				uint32_t value;
				memcpy(&value,p,4);
				if(!public_address(value)){
					*address4=0;
					return EACCES;
				}
				memcpy(address4,p,4);
			}else{
				if(!public_address6(p)){
					*address6=0;
					return EACCES;
				}
				memcpy(address6,p,16);
			}
		}
		p+=rdlen;
	}
	for(unsigned i=0;i<authority+additional;i++){
		unsigned rdlen;
		p=dns_skip_name(data,p,end);
		if(!p||(size_t)(end-p)<10)return EPROTO;
		rdlen=(unsigned)((p[8]<<8)|p[9]);
		p+=10;
		if((size_t)rdlen>(size_t)(end-p))return EPROTO;
		p+=rdlen;
	}
	if(*address4||memcmp(address6,(uint32_t[4]){0},16))return 0;
	return ENOENT;
}

static const cJSON*validation_config(netd*n){
	const cJSON*cfg=cJSON_GetObjectItemCaseSensitive(n->config,"validation");
	if(!cJSON_IsObject(cfg)||!net_json_bool(cfg,"enabled",false))return NULL;
	return cfg;
}

static const char*validation_state(netd_connection*c){
	return c->validation[0]?c->validation:"unvalidated";
}

static void validator_close(netd*n){
	if(n->validator.fd_valid&&n->validator.fd>=0)close(n->validator.fd);
	n->validator.fd=-1;
	n->validator.fd_valid=false;
	n->validator.active=false;
	n->validator.step=NETD_PROBE_IDLE;
	n->validator.tx_len=n->validator.tx_done=0;
	n->validator.rx_len=0;
}

static bool private_address(uint32_t address){
	uint32_t host=ntohl(address);
	return !host||
		(host&0xff000000U)==0x00000000U||
		(host&0xff000000U)==0x7f000000U||
		(host&0xff000000U)==0x0a000000U||
		(host&0xfff00000U)==0xac100000U||
		(host&0xffc00000U)==0x64400000U||
		(host&0xffff0000U)==0xa9fe0000U||
		(host&0xffffff00U)==0xc0000000U||
		(host&0xffffff00U)==0xc0000200U||
		(host&0xffff0000U)==0xc0a80000U||
		(host&0xfffe0000U)==0xc6120000U||
		(host&0xffffff00U)==0xc6336400U||
		(host&0xffffff00U)==0xcb007100U||
		(host&0xf0000000U)==0xe0000000U||
		(host&0xf0000000U)==0xf0000000U||
		host==0xffffffffU;
}

static bool public_address(uint32_t address){
	return !private_address(address);
}

static bool public_address6(const unsigned char*address){
	static const unsigned char zero[12]={0};
	if((address[0]&0xfe)==0xfc)return false;
	if(address[0]==0xfe&&(address[1]&0xc0)==0x80)return false;
	if(!memcmp(address,zero,12))return false;
	if(address[0]==0x20&&address[1]==0x01&&address[2]==0x0d&&
	   address[3]==0xb8)return false;
	if(!memcmp(address,zero,15)&&address[15]==1)return false;
	if(!memcmp(address,zero,10)&&address[10]==0xff&&address[11]==0xff)
		return false;
	if(address[0]==0xff)return false;
	return true;
}

static bool portal_hostname(const char*host,const char*end){
	size_t labels=0;
	if(!host||!end||host>=end||end-host>NETD_VALIDATE_HOST_MAX)return false;
	if((size_t)(end-host)==strlen("localhost")&&
	   ascii_equal_ci(host,"localhost",strlen("localhost")))return false;
	if((size_t)(end-host)==strlen("router.local")&&
	   ascii_equal_ci(host,"router.local",strlen("router.local")))return false;
	if((size_t)(end-host)==strlen("metadata.google.internal")&&
	   ascii_equal_ci(host,"metadata.google.internal",
	   strlen("metadata.google.internal")))return false;
	if(end[-1]=='.')return false;
	for(const char*at=host;at<end;at=strchr(at,'.')?strchr(at,'.')+1:end){
		const char*dot=memchr(at,'.',(size_t)(end-at));
		const char*label_end=dot?:end;
		if(label_end==at||label_end-at>63)return false;
		labels++;
		if(!dot)break;
	}
	if((size_t)(end-host)>=6&&!strncasecmp(end-6,".local",6))return false;
	const char*last=strrchr(host,'.');
	return labels>1&&last&&!(last[1]>='0'&&last[1]<='9');
}

bool netd_probe_redirect_resolved(const char*location,uint32_t address4,
	const uint32_t address6[4]){
	netd_probe_url url;
	bool has6=address6&&memcmp(address6,(uint32_t[4]){0},16);
	if(!address4&&!has6)return false;
	if(!location||!location[0]||strlen(location)>NETD_VALIDATE_PORTAL_MAX)
		return false;
	if(strncmp(location,"http://",7)||netd_probe_parse_url(location,&url))
		return false;
	if(url.numeric||!portal_hostname(url.host,url.host+strlen(url.host)))
		return false;
	if(address4&&!public_address(address4))return false;
	if(has6&&!public_address6((const unsigned char*)address6))
		return false;
	return true;
}

bool netd_probe_redirect_allowed(const char*location){
	netd_probe_url url;
	if(!location||!location[0]||strlen(location)>NETD_VALIDATE_PORTAL_MAX)
		return false;
	if(strncmp(location,"http://",7)||netd_probe_parse_url(location,&url))
		return false;
	return !url.numeric&&portal_hostname(url.host,url.host+strlen(url.host));
}

void netd_validate_connection_reset(netd*n,netd_connection*c){
	if(n->validator.fd>=0&&n->validator.conn<n->nconnections&&
	   &n->connections[n->validator.conn]==c)
		validator_close(n);
	strlcpy(c->validation,"unvalidated",sizeof(c->validation));
	c->portal_url[0]=0;
	c->validate_due_ms=0;
	c->validated_ms=0;
	c->generation++;
	if(!c->generation)c->generation=1;
}

static uint64_t ipv4_hash(const cJSON*items,uint64_t hash){
	const cJSON*item;
	cJSON_ArrayForEach(item,items)
		if(net_json_int(item,"family",0,0,128)==4)
			hash=(hash^netd_json_hash(item))*1099511628211ULL;
	return hash;
}

void netd_validate_network_changed(netd*n,netd_connection*c){
	netd_link*link=c?netd_link_find(n,c->link):NULL;
	if(!c)return;
	uint64_t network_hash=ipv4_hash(link?link->addresses:NULL,1469598103934665603ULL);
	network_hash=ipv4_hash(link?link->routes:NULL,network_hash);
	cJSON*record=netd_connection_dns(n,c);
	const cJSON*server;
	cJSON_ArrayForEach(server,cJSON_GetObjectItemCaseSensitive(record,"servers")){
		struct in_addr ip;
		int64_t valid=net_json_i64(server,"valid_until_ms",0,0,INT64_MAX);
		if(valid&&(uint64_t)valid<=net_now_ms())continue;
		if(inet_pton(AF_INET,net_json_string(server,"address",""),&ip)!=1)continue;
		network_hash=(network_hash^ip.s_addr)*1099511628211ULL;
		network_hash=(network_hash^net_json_int(server,"port",53,1,65535))*1099511628211ULL;
	}
	cJSON_Delete(record);
	if(!c->validate_network_hash||c->validate_network_hash!=network_hash)
		netd_validate_connection_reset(n,c);
	c->validate_network_hash=network_hash;
}

void netd_validate_config_reset(netd*n){
	validator_close(n);
	n->validate_next=0;
	for(size_t i=0;i<n->nconnections;i++)
		netd_validate_connection_reset(n,&n->connections[i]);
}

#ifdef CONFIG_SELFTEST
void netd_validate_test_fail_dns_socket(netd*n,bool fail){
	if(n)n->validator.fail_dns_socket=fail;
}

#endif

void netd_validate_init(netd*n){
	n->validator.fd=-1;
	n->validator.fd_valid=false;
	n->validator.active=false;
#ifdef CONFIG_SELFTEST
	n->validator.fail_dns_socket=false;
#endif
	n->validator.step=NETD_PROBE_IDLE;
	for(size_t i=0;i<n->nconnections;i++)
		if(!n->connections[i].validation[0])
			strlcpy(n->connections[i].validation,"unvalidated",
				sizeof(n->connections[i].validation));
}

void netd_validate_stop(netd*n){
	netd_validate_config_reset(n);
}

static void validation_finish(netd*n,const char*state,const char*portal){
	netd_validator*v=&n->validator;
	const cJSON*cfg=validation_config(n);
	netd_connection*c;
	netd_connection*owner;
	uint64_t now=net_now_ms();
	unsigned retry=cfg?(unsigned)net_json_int(cfg,"retry_ms",30000,1000,
		3600000):30000U;
	unsigned interval=cfg?(unsigned)net_json_int(cfg,"interval_ms",120000,
		30000,86400000):120000U;
	c=&n->connections[v->conn];
	owner=&n->connections[v->conn];
	if(v->generation!=owner->generation){
		validator_close(n);
		return;
	}
	strlcpy(c->validation,state,sizeof(c->validation));
	if(portal&&portal[0])
		strlcpy(c->portal_url,portal,sizeof(c->portal_url));
	else
		c->portal_url[0]=0;
	c->validated_ms=!strcmp(state,"validated")?now:0;
	c->validate_due_ms=now+(c->validated_ms?interval:retry);
	n->validate_not_before=c->validate_due_ms;
	validator_close(n);
}

static int validator_bind_device(netd*n,int fd){
	netd_connection*c=&n->connections[n->validator.conn];
	netd_link*link=netd_link_find(n,c->link);
	if(!link||!link->name[0])return ENODEV;
	if(setsockopt(fd,SOL_SOCKET,SO_BINDTODEVICE,link->name,
	   (socklen_t)(strlen(link->name)+1))<0)return errno;
	return 0;
}

static int begin_http(netd*n,const cJSON*cfg){
	netd_validator*v=&n->validator;
	struct sockaddr_in address={
		.sin_family=AF_INET,
		.sin_port=htons(v->url.port),
	};
	char host_header[NETD_VALIDATE_HOST_MAX+8];
	int length,timeout,r=0;
	address.sin_addr.s_addr=v->address;
	v->fd=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
	if(v->fd<0)return errno;
	v->fd_valid=true;
	if((r=validator_bind_device(n,v->fd)))goto fail;
	if(connect(v->fd,(struct sockaddr*)&address,sizeof(address))<0&&
	   errno!=EINPROGRESS)goto fail;
	if(v->url.port==VALIDATE_HTTP_PORT)
		strlcpy(host_header,v->url.host,sizeof(host_header));
	else if(snprintf(host_header,sizeof(host_header),"%s:%u",
	   v->url.host,v->url.port)>=(int)sizeof(host_header))
		{r=ENOBUFS;goto fail;}
	length=snprintf((char*)v->tx,sizeof(v->tx),
		"GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n"
		"User-Agent: AuxiliaryOS-netd\r\nAccept: */*\r\n"
		"Cache-Control: no-cache\r\n\r\n",
		v->url.path,host_header);
	if(length<0||(size_t)length>=sizeof(v->tx)){r=ENOBUFS;goto fail;}
	v->tx_len=(size_t)length;
	timeout=net_json_int(cfg,"timeout_ms",3000,500,10000);
	v->deadline=MIN(v->finish_ms,net_now_ms()+(uint64_t)timeout);
	v->step=NETD_PROBE_CONNECT;
	v->active=true;
	return 0;
fail:
	if(!r)r=errno;
	validator_close(n);
	return r;
}

static int probe_resolver(netd*n,netd_connection*c,struct sockaddr_in*address,
	unsigned*selected,unsigned*count){
	cJSON*record=netd_connection_dns(n,c);
	if(!record)return ENOMEM;
	const cJSON*servers=cJSON_GetObjectItemCaseSensitive(record,"servers");
	uint64_t now=net_now_ms();
	int result=ENETUNREACH;
	unsigned index=0;
	const cJSON*server;
	cJSON_ArrayForEach(server,servers){
		if(index++<*selected)continue;
		int64_t valid=net_json_i64(server,"valid_until_ms",0,0,INT64_MAX);
		if(valid&&(uint64_t)valid<=now)continue;
		if(inet_pton(AF_INET,net_json_string(server,"address",""),
		   &address->sin_addr)!=1)continue;
		address->sin_port=htons(net_json_int(server,"port",VALIDATE_DNS_PORT,1,65535));
		*selected=index-1;
		result=0;
		break;
	}
	if(count)*count=cJSON_GetArraySize(servers);
	cJSON_Delete(record);
	return result;
}

static int send_dns(netd*n,netd_connection*c,unsigned type){
	netd_validator*v=&n->validator;
	struct sockaddr_in address={.sin_family=AF_INET};
	int r;
	if(net_now_ms()>=v->finish_ms)return ETIMEDOUT;
	r=probe_resolver(n,c,&address,&v->resolver,&v->resolver_count);
	if(r)return r;
	{
		uint8_t random_bytes[2];
		if(getrandom(random_bytes,sizeof(random_bytes),0)!=
		   (ssize_t)sizeof(random_bytes))return errno;
		v->dns_id=(uint16_t)((random_bytes[0]<<8)|random_bytes[1]);
	}
	r=dns_build(v->url.host,v->dns_id,type,v->tx,sizeof(v->tx),&v->tx_len);
	if(r)return r;
	v->fd=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
	if(v->fd<0)return errno;
	v->fd_valid=true;
	if((r=validator_bind_device(n,v->fd)))goto fail;
#ifdef CONFIG_SELFTEST
	if(v->fail_dns_socket){r=EIO;goto fail;}
#endif
	v->active=true;
	if(connect(v->fd,(struct sockaddr*)&address,sizeof(address))<0){
		r=errno;
		goto fail;
	}
	if(send(v->fd,v->tx,v->tx_len,MSG_NOSIGNAL)<0){
		r=errno;
		goto fail;
	}
	return 0;
fail:
	validator_close(n);
	return r;
}

static int begin_dns(netd*n,netd_connection*c,const cJSON*cfg,
	unsigned resolver){
	netd_validator*v=&n->validator;
	uint64_t now=net_now_ms();
	int r;
	if(!resolver){
		r=netd_probe_parse_url(net_json_string(cfg,"http_url",""),&v->url);
		if(r)return r;
		v->finish_ms=now+(uint64_t)net_json_int(cfg,"timeout_ms",3000,500,10000);
		v->conn=(unsigned)(c-n->connections);
		v->generation=c->generation;
		v->dns_ok=false;
		v->resolver=0;
		v->rx_len=v->tx_len=v->tx_done=0;
		v->address=0;
		if(v->url.numeric){
			v->dns_ok=true;
			if(inet_pton(AF_INET,v->url.host,&v->address)!=1)return EINVAL;
			return begin_http(n,cfg);
		}
	}
	v->resolver=resolver;
	r=send_dns(n,c,VALIDATE_DNS_QTYPE_A);
	if(r)return r;
	v->deadline=now+(v->finish_ms-now)/(v->resolver_count-v->resolver);
	v->step=NETD_PROBE_DNS;
	return 0;
}

static int portal_query(netd*n,netd_connection*c,unsigned type){
	netd_validator*v=&n->validator;
	validator_close(n);
	int r=send_dns(n,c,type);
	if(r)return r;
	v->portal_type=type;
	v->deadline=v->finish_ms;
	v->step=NETD_PROBE_PORTAL_DNS;
	return 0;
}

static void fail_probe(netd*n){
	netd_connection*c=&n->connections[n->validator.conn];
	c->portal_url[0]=0;
	c->validated_ms=0;
	validation_finish(n,n->validator.dns_ok?"partial":"no-network",NULL);
}

static bool retry_dns_resolver(netd*n,const cJSON*cfg){
	netd_validator*v=&n->validator;
	netd_connection*c=&n->connections[v->conn];
	if(net_now_ms()>=v->finish_ms)return false;
	validator_close(n);
	for(v->resolver++;v->resolver<v->resolver_count;v->resolver++){
		if(!begin_dns(n,c,cfg,v->resolver))return true;
	}
	return false;
}

static void dns_result(netd*n,const cJSON*cfg){
	netd_validator*v=&n->validator;
	ssize_t received;
	int r;
	received=recv(v->fd,v->rx,sizeof(v->rx),0);
	if(received<0){
		if(errno==EAGAIN||errno==EWOULDBLOCK)return;
		if(retry_dns_resolver(n,cfg))return;
		fail_probe(n);
		return;
	}
	if(received==0||received>NETD_VALIDATE_PACKET_MAX){
		if(retry_dns_resolver(n,cfg))return;
		fail_probe(n);
		return;
	}
	r=netd_probe_dns_parse(v->rx,(size_t)received,v->dns_id,v->url.host,
		VALIDATE_DNS_QTYPE_A,&v->address,v->address6);
	if(r){
		if(retry_dns_resolver(n,cfg))return;
		validation_finish(n,"no-network",NULL);
		return;
	}
	validator_close(n);
	v->dns_ok=true;
	r=begin_http(n,cfg);
	if(r)validation_finish(n,"partial",NULL);
}

static void connect_result(netd*n){
	netd_validator*v=&n->validator;
	int error=0;
	socklen_t length=sizeof(error);
	if(getsockopt(v->fd,SOL_SOCKET,SO_ERROR,&error,&length)<0||error){
		fail_probe(n);
		return;
	}
	v->step=NETD_PROBE_SEND;
}

static void send_result(netd*n){
	netd_validator*v=&n->validator;
	ssize_t sent;
	sent=send(v->fd,v->tx+v->tx_done,v->tx_len-v->tx_done,
		MSG_DONTWAIT|MSG_NOSIGNAL);
	if(sent<0){
		if(errno==EAGAIN||errno==EWOULDBLOCK)return;
		fail_probe(n);
		return;
	}
	v->tx_done+=(size_t)sent;
	if(v->tx_done<v->tx_len)return;
	v->step=NETD_PROBE_RECV;
	v->rx_len=0;
}

static void http_result(netd*n,const cJSON*cfg){
	netd_validator*v=&n->validator;
	ssize_t received;
	int expect;
	netd_probe_http http;
	netd_connection*c=&n->connections[n->validator.conn];
	const unsigned char*terminator;
	int r;
	received=recv(v->fd,v->rx+v->rx_len,sizeof(v->rx)-v->rx_len-1,0);
	if(received<0){
		if(errno==EAGAIN||errno==EWOULDBLOCK)return;
		fail_probe(n);
		return;
	}
	if(!received){
		validation_finish(n,v->dns_ok?"partial":"no-network",NULL);
		return;
	}
	v->rx_len+=(size_t)received;
	v->rx[v->rx_len]=0;
	terminator=bounded_find(v->rx,v->rx_len,
		(const unsigned char*)"\r\n\r\n",4);
	if(!terminator)return;
	r=netd_probe_parse_http(v->rx,(size_t)(terminator-v->rx)+4,&http);
	if(r){
		validation_finish(n,v->dns_ok?"partial":"no-network",NULL);
		return;
	}
	expect=net_json_int(cfg,"expect_status",204,100,599);
	if((int)http.status==expect)
		validation_finish(n,"validated",NULL);
	else if(http.status>=300&&http.status<400&&http.has_location){
		strlcpy(v->portal_location,http.location,sizeof(v->portal_location));
		v->address=0;
		if(!netd_probe_redirect_allowed(http.location)||
		   netd_probe_parse_url(http.location,&v->url)||
		   portal_query(n,c,VALIDATE_DNS_QTYPE_A))
			validation_finish(n,"partial",NULL);
	}
	else
		validation_finish(n,v->dns_ok?"partial":"no-network",NULL);
}

void netd_validate_dispatch(netd*n){
	netd_validator*v=&n->validator;
	const cJSON*cfg=validation_config(n);
	if(v->fd<0||!cfg)return;
	netd_connection*owner=&n->connections[v->conn];
	if(v->generation!=owner->generation||
	   !owner->default4||strcmp(owner->state,"connected")){
		netd_validate_connection_reset(n,owner);
		return;
	}
	if(net_now_ms()>=v->deadline){
		if(v->step==NETD_PROBE_DNS&&retry_dns_resolver(n,cfg))return;
		fail_probe(n);
		return;
	}
	switch(v->step){
	case NETD_PROBE_DNS:
		dns_result(n,cfg);
		break;
	case NETD_PROBE_PORTAL_DNS:{
		uint32_t address4=0,address6[4]={0};
		int result;
		ssize_t received;
		received=recv(v->fd,v->rx,sizeof(v->rx),0);
		if(received<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return;
		if(received<=0){validation_finish(n,"partial",NULL);return;}
		result=netd_probe_dns_parse(v->rx,(size_t)received,v->dns_id,
			v->url.host,v->portal_type,&address4,address6);
		if(result&&result!=ENOENT){validation_finish(n,"partial",NULL);break;}
		if(v->portal_type==VALIDATE_DNS_QTYPE_A){
			v->address=address4;
			if(portal_query(n,owner,VALIDATE_DNS_QTYPE_AAAA))
				validation_finish(n,"partial",NULL);
		}else if(netd_probe_redirect_resolved(v->portal_location,v->address,address6))
			validation_finish(n,"captive",v->portal_location);
		else
			validation_finish(n,"partial",NULL);
		break;
	}
	case NETD_PROBE_CONNECT:
		connect_result(n);
		break;
	case NETD_PROBE_SEND:
		send_result(n);
		break;
	case NETD_PROBE_RECV:
		http_result(n,cfg);
		break;
	default:
		validator_close(n);
		break;
	}
}

int netd_validate_poll_fd(netd*n,short*events){
	netd_validator*v=&n->validator;
	if(events)*events=0;
	if(v->fd<0)return -1;
	*events=(v->step==NETD_PROBE_DNS||v->step==NETD_PROBE_PORTAL_DNS||v->step==NETD_PROBE_RECV)?
		POLLIN:POLLOUT;
	return v->fd;
}

void netd_validate_wake(netd*n,int fd,short revents){
	if(fd>=0&&fd==n->validator.fd&&(revents||net_now_ms()>=n->validator.deadline))
		netd_validate_dispatch(n);
}

int netd_validate_poll_timeout(netd*n,int maximum){
	int result=maximum<0?INT_MAX:maximum;
	if(n->validator.fd>=0){
		uint64_t now=net_now_ms(),deadline=n->validator.deadline;
		int left=deadline<=now?0:(int)MIN(deadline-now,(uint64_t)INT_MAX);
		result=MIN(result,left);
	}
	return result;
}

void netd_validate_tick(netd*n){
	netd_validator*v=&n->validator;
	const cJSON*cfg;
	uint64_t now=net_now_ms();
	if(!n->config)return;
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		if((!c->default4||strcmp(c->state,"connected"))&&
		   strcmp(validation_state(c),"unvalidated"))
			netd_validate_connection_reset(n,c);
	}
	cfg=validation_config(n);
	if(!cfg){
		if(v->fd>=0)validator_close(n);
		return;
	}
	if(v->fd>=0){
		if(now>=v->deadline){
			if(v->step==NETD_PROBE_DNS&&retry_dns_resolver(n,cfg))
				return;
			fail_probe(n);
		}
		return;
	}
	for(size_t k=0;k<n->nconnections;k++){
		size_t index=(n->validate_next+k)%n->nconnections;
		netd_connection*c=&n->connections[index];
		int r;
		if(strcmp(c->state,"connected")||!c->default4)continue;
		if(!c->validate_due_ms)c->validate_due_ms=now;
		if(now<c->validate_due_ms)continue;
		if(now<n->validate_not_before)continue;
		n->validate_not_before=now+(uint64_t)net_json_int(cfg,"retry_ms",30000,1000,3600000);
		strlcpy(c->validation,"validating",sizeof(c->validation));
		c->portal_url[0]=0;
		c->validated_ms=0;
		r=begin_dns(n,c,cfg,0);
		if(r){
			strlcpy(c->validation,"no-network",sizeof(c->validation));
			c->portal_url[0]=0;
			c->validated_ms=0;
			c->validate_due_ms=now+(uint64_t)net_json_int(cfg,"retry_ms",
				30000,1000,3600000);
			return;
		}
		n->validate_next=(unsigned)(index+1);
		return;
	}
}
