/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"httpd.h"
#include<conf.h>
#include<netdb.h>
#include<netinet/tcp.h>
#include<mbedtls/upstream/include/mbedtls/sha256.h>
#include<sys/ioctl.h>
#include<sys/timerfd.h>

#ifndef HTTPD_SELFTEST_LISTENER_STARTED
#define HTTPD_SELFTEST_LISTENER_STARTED(index) ((void)0)
#endif
#ifndef HTTPD_SELFTEST_LISTENER_BOUND
#define HTTPD_SELFTEST_LISTENER_BOUND(index) ((void)0)
#endif
#ifndef HTTPD_SELFTEST_LISTENER_FAIL
#define HTTPD_SELFTEST_LISTENER_FAIL(index) false
#endif
#ifndef HTTPD_SELFTEST_STARTUP_RESULT
#define HTTPD_SELFTEST_STARTUP_RESULT(accepted,error) ((void)0)
#endif
#ifndef HTTPD_SELFTEST_APPLIED
#define HTTPD_SELFTEST_APPLIED(accepted,error) ((void)0)
#endif
#ifndef HTTPD_SELFTEST_LISTENER_RESTORE_FAIL
#define HTTPD_SELFTEST_LISTENER_RESTORE_FAIL(index) false
#endif
#ifndef HTTPD_LISTENER_RETRY_DELAY_MS
#define HTTPD_LISTENER_RETRY_DELAY_MS 1000U
#endif
#ifndef HTTPD_SELFTEST_ACCEPTED
#define HTTPD_SELFTEST_ACCEPTED(connection) ((void)0)
#endif
#ifndef HTTPD_SELFTEST_DISPATCH
#define HTTPD_SELFTEST_DISPATCH(connection) ((void)0)
#endif
#ifndef HTTPD_SELFTEST_SERVED
#define HTTPD_SELFTEST_SERVED(connection) ((void)0)
#endif
#ifndef HTTPD_SELFTEST_BODY_WAIT
#define HTTPD_SELFTEST_BODY_WAIT(connection) ((void)0)
#endif

enum{
	CONN_HEADER,
	CONN_CONTINUE,
	CONN_BODY_FIXED,
	CONN_BODY_CHUNK_SIZE,
	CONN_BODY_CHUNK_DATA,
	CONN_BODY_CHUNK_END,
	CONN_BODY_TRAILERS,
	CONN_DISPATCH,
	CONN_WRITE,
	CONN_CLOSE,
};

typedef struct httpd_response{
	int status;
	char reason[64];
	httpd_header headers[HTTPD_MAX_HEADERS];
	size_t header_count;
	const unsigned char*body;
	size_t body_length;
	int body_fd;
	off_t body_offset;
	bool chunked,head,close,body_owned;
}httpd_response;

typedef ssize_t(*httpd_read_fn)(httpd_connection*,void*,size_t);
typedef ssize_t(*httpd_write_fn)(httpd_connection*,const void*,size_t);

typedef struct httpd_auth_client{
	char address[HTTPD_MAX_ADDRESS];
	uint64_t window;
	unsigned failures;
}httpd_auth_client;
typedef struct httpd_auth_budget{
	char secret[HTTPD_MAX_PATH];
	uint64_t window;
	unsigned failures;
}httpd_auth_budget;

struct httpd_connection{
	int fd;
	httpd_read_fn transport_read;
	httpd_write_fn transport_write;
	void*transport_state;
	httpd_config*config;
	const httpd_route*active_route;
	char client[HTTPD_MAX_ADDRESS];
	char remote[64];
	unsigned char*input;
	size_t input_offset,input_length,input_capacity;
	unsigned char read_buffer[8192];
	httpd_request request;
	httpd_response response;
	int state,next_state;
	size_t body_expected,body_used,chunk_left,chunk_total;
	size_t chunk_count,metadata_used;
	uint64_t header_deadline,body_deadline,keepalive_deadline,write_deadline,write_total_deadline;
	unsigned char*output;
	size_t output_offset,output_length,output_capacity;
	size_t body_sent,request_count;
	bool eof,chunked_input;
	unsigned char auth_digest[32];
	uint64_t auth_cached_at;
	bool auth_cached;
};

struct httpd_server{
	int bus,subscription,status_bus,apply_property,listeners[HTTPD_MAX_LISTENERS];
	struct sockaddr_storage listener_addresses[HTTPD_MAX_LISTENERS];
	socklen_t listener_address_lengths[HTTPD_MAX_LISTENERS];
	size_t listener_count;
	httpd_config*config;
	uint64_t reconnect_at,accept_pause_until,apply_generation;
	unsigned reconnect_delay;
	httpd_auth_client*auth_clients;
	httpd_auth_budget*auth_budgets;
	bool dirty,running,listener_degraded;
	uint64_t listener_retry_at;
};

static volatile sig_atomic_t httpd_stop;

static void stop_signal(int signal){
	(void)signal;
	httpd_stop=1;
}

static uint64_t monotonic_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static bool text_value(const ipcbus_value*value,const char**text,size_t*length){
	size_t size;
	const char*string;
	if(!value||!(string=ipcbus_value_as_string(value,&size)))return false;
	if(memchr(string,0,size))return false;
	if(text)*text=string;
	if(length)*length=size;
	return true;
}

static const char*map_string(const ipcbus_value*map,const char*key){
	const char*text=NULL;
	if(!text_value(ipcbus_value_get(map,key),&text,NULL))return NULL;
	return text;
}

static const ipcbus_value*map_value(const ipcbus_value*map,const char*key){
	return ipcbus_value_get(map,key);
}

static bool map_bool(const ipcbus_value*map,const char*key,bool fallback){
	bool value;
	const ipcbus_value*item=map_value(map,key);
	return item&&ipcbus_value_as_bool(item,&value)?value:fallback;
}

static uint64_t map_uint(const ipcbus_value*map,const char*key,uint64_t fallback){
	int64_t value;
	const ipcbus_value*item=map_value(map,key);
	if(!item||!ipcbus_value_as_int(item,&value)||value<0)return fallback;
	return (uint64_t)value;
}

static bool copy_string(char*out,size_t size,const char*value){
	size_t length;
	if(!out||!size||!value)return false;
	length=strlen(value);
	if(length>=size){errno=ENAMETOOLONG;return false;}
	memcpy(out,value,length+1);
	return true;
}

static bool path_valid(const char*path){
	if(!path||path[0]!='/'||strlen(path)>=HTTPD_MAX_PATH)return false;
	if(strstr(path,"/../")||strstr(path,"/./")||!strcmp(path,"/..")||
		!strcmp(path,"/."))return false;
	return true;
}

static bool token_character(unsigned char c){
	return c&&(isalnum(c)||strchr("!#$%&'*+-.^_`|~",c));
}

static bool header_valid(const char*name,const char*value){
	if(!name||!*name||strlen(name)>=HTTPD_MAX_TOKEN)return false;
	for(const unsigned char*p=(const unsigned char*)name;*p;p++)
		if(!token_character(*p))return false;
	if(!value||strlen(value)>=HTTPD_MAX_PATH)return false;
	for(const unsigned char*p=(const unsigned char*)value;*p;p++)
		if(*p=='\r'||*p=='\n'||*p==0)return false;
	return true;
}

static int add_header(httpd_header*headers,size_t*count,size_t capacity,
	const char*name,const char*value){
	httpd_header*header;
	if(*count>=capacity||!header_valid(name,value)){errno=EINVAL;return -1;}
	header=&headers[(*count)++];
	copy_string(header->name,sizeof(header->name),name);
	copy_string(header->value,sizeof(header->value),value);
	return 0;
}

static int parse_headers(const ipcbus_value*map,httpd_header*headers,size_t*count){
	if(!map)return 0;
	if(ipcbus_value_type(map)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	for(size_t i=0;i<ipcbus_value_count(map);i++){
		const char*name=ipcbus_value_key_at(map,i),*value=NULL;
		if(!text_value(ipcbus_value_get(map,name),&value,NULL)||*count>=HTTPD_MAX_HEADERS||
			add_header(headers,count,HTTPD_MAX_HEADERS,name,value)<0)return -1;
	}
	return 0;
}

static int auth_validate(const httpd_auth*auth){
	bool basic;
	if(!auth->enabled)return 0;
	basic=!strcmp(auth->type,"basic");
	if(!basic&&strcmp(auth->type,"token")){errno=EINVAL;return -1;}
	if(auth->secret[0]&&auth->secret[0]!='/'){errno=EINVAL;return -1;}
	if(auth->secret[0]){
		if(basic&&!auth->user[0]){errno=EINVAL;return -1;}
		return 0;
	}
	if(basic){
		if(!auth->user[0]||!auth->password[0]){errno=EINVAL;return -1;}
	}else if(!auth->token[0]){errno=EINVAL;return -1;}
	return 0;
}

static int parse_auth(const ipcbus_value*value,const httpd_auth*base,httpd_auth*out){
	httpd_auth auth=base?*base:(httpd_auth){0};
	const char*string;
	if(!value){*out=auth;return 0;}
	if(ipcbus_value_type(value)==IPCBUS_TYPE_STRING){
		if(!text_value(value,&string,NULL)||strlen(string)>=sizeof(auth.type)){
			errno=EINVAL;return -1;
		}
		if(!strcmp(string,"none")){*out=(httpd_auth){0};return 0;}
		if(!copy_string(auth.type,sizeof(auth.type),string))return -1;
		auth.enabled=true;
		if(auth_validate(&auth)<0)return -1;
		*out=auth;return 0;
	}
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if((string=map_string(value,"type"))){
		if(strlen(string)>=sizeof(auth.type)){errno=EINVAL;return -1;}
		if(!strcmp(string,"none")){*out=(httpd_auth){0};return 0;}
		if(!copy_string(auth.type,sizeof(auth.type),string))return -1;
	}
	const ipcbus_value*enabled=map_value(value,"enabled");
	if(enabled){
		bool value;
		if(!ipcbus_value_as_bool(enabled,&value)||!value){errno=EINVAL;return -1;}
	}
	if((string=map_string(value,"user"))&&!copy_string(auth.user,sizeof(auth.user),string))return -1;
	if((string=map_string(value,"password"))&&
		!copy_string(auth.password,sizeof(auth.password),string))return -1;
	if((string=map_string(value,"token"))&&!copy_string(auth.token,sizeof(auth.token),string))return -1;
	if((string=map_string(value,"secret"))&&!copy_string(auth.secret,sizeof(auth.secret),string))return -1;
	auth.enabled=true;
	if(auth_validate(&auth)<0)return -1;
	*out=auth;
	return 0;
}

static int parse_methods(const ipcbus_value*value,httpd_route*route){
	if(!value||ipcbus_value_type(value)!=IPCBUS_TYPE_ARRAY||!ipcbus_value_count(value)){
		errno=EINVAL;return -1;
	}
	for(size_t i=0;i<ipcbus_value_count(value);i++){
		const char*method=NULL;
		if(!text_value(ipcbus_value_at(value,i),&method,NULL)||strlen(method)>=16||
			route->method_count>=HTTPD_MAX_METHODS){errno=EINVAL;return -1;}
		for(const unsigned char*p=(const unsigned char*)method;*p;p++)
			if(!isalnum(*p)&&!strchr("!#$%&'*+-.^_`|~",*p)){errno=EINVAL;return -1;}
		copy_string(route->methods[route->method_count++],16,method);
	}
	return 0;
}

static int parse_permissions(const ipcbus_value*value,httpd_route*route){
	if(!value)return 0;
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_ARRAY||
		ipcbus_value_count(value)>HTTPD_MAX_PERMISSIONS){
		errno=EINVAL;return -1;
	}
	for(size_t i=0;i<ipcbus_value_count(value);i++){
		const char*path=NULL;
		if(!text_value(ipcbus_value_at(value,i),&path,NULL)||!path_valid(path)||
			strlen(path)>=HTTPD_MAX_PATH){
			errno=EINVAL;return -1;
		}
		copy_string(route->permissions[route->permission_count++],HTTPD_MAX_PATH,path);
	}
	return 0;
}

static bool script_identity_allowed(uint64_t identity){
	return identity==HTTPD_DEFAULT_SCRIPT_UID||
		(identity>=HTTPD_SCRIPT_APP_UID_MIN&&identity<=HTTPD_SCRIPT_APP_UID_MAX);
}

static int parse_route(const ipcbus_value*value,const char*default_path,
	const httpd_auth*global_auth,bool default_prefix,httpd_route*route){
	const char*string;
	const ipcbus_value*handler;
	memset(route,0,sizeof(*route));
	route->timeout_ms=HTTPD_DEFAULT_SCRIPT_TIMEOUT;
	route->memory_bytes=HTTPD_DEFAULT_SCRIPT_MEMORY;
	route->max_response=HTTPD_DEFAULT_RESPONSE;
	route->uid=HTTPD_DEFAULT_SCRIPT_UID;route->set_uid=true;
	route->gid=HTTPD_DEFAULT_SCRIPT_GID;route->set_gid=true;
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	string=map_string(value,"path");
	if(!string)string=default_path;
	if(!path_valid(string)){errno=EINVAL;return -1;}
	copy_string(route->path,sizeof(route->path),string);
	route->prefix=map_bool(value,"prefix",default_prefix);
	handler=map_value(value,"handler");
	if(handler){
		if(!text_value(handler,&string,NULL)){errno=EINVAL;return -1;}
		if(!strcmp(string,"static"))route->is_static=true;
		else if(!strcmp(string,"script"))route->is_static=false;
		else{errno=EINVAL;return -1;}
	}else route->is_static=map_value(value,"root")!=NULL;
	if(route->is_static){
		string=map_string(value,"root");
		if(!string||string[0]!='/'){errno=EINVAL;return -1;}
		copy_string(route->root,sizeof(route->root),string);
		string=map_string(value,"index");
		if(string&&string[0])copy_string(route->index,sizeof(route->index),string);
	}else{
		string=map_string(value,"file");
		if(!string||string[0]!='/'){errno=EINVAL;return -1;}
		copy_string(route->file,sizeof(route->file),string);
		string=map_string(value,"engine");
		if(string){
			if(strlen(string)>=sizeof(route->engine)){errno=EINVAL;return -1;}
			copy_string(route->engine,sizeof(route->engine),string);
		}else{
			string=strrchr(route->file,'.');
			if(!string||strlen(string+1)>=sizeof(route->engine)){errno=EINVAL;return -1;}
			copy_string(route->engine,sizeof(route->engine),string+1);
		}
		route->timeout_ms=map_uint(value,"timeout_ms",route->timeout_ms);
		if(route->timeout_ms>HTTPD_MAX_SCRIPT_TIMEOUT)route->timeout_ms=HTTPD_MAX_SCRIPT_TIMEOUT;
		route->memory_bytes=map_uint(value,"memory_bytes",route->memory_bytes);
		route->max_response=map_uint(value,"max_response",route->max_response);
		route->trusted=map_bool(value,"trusted",false);
		if(parse_permissions(map_value(value,"permissions"),route)<0)return -1;
	}
	if(!route->timeout_ms|| !route->memory_bytes||!route->max_response){errno=EINVAL;return -1;}
	if(parse_methods(map_value(value,"methods"),route)<0)return -1;
	if(parse_headers(map_value(value,"headers"),route->headers,&route->header_count)<0)return -1;
	string=map_string(value,"cors");
	if(string)copy_string(route->cors,sizeof(route->cors),string);
	route->chunked=map_bool(value,"chunked",false);
	const ipcbus_value*value_auth=map_value(value,"auth");
	if(!value_auth&&!global_auth->enabled){errno=EACCES;return -1;}
	if(parse_auth(value_auth,global_auth,&route->auth)<0)return -1;
	uint64_t uid=map_uint(value,"uid",UINT64_MAX),gid=map_uint(value,"gid",UINT64_MAX);
	if(uid!=UINT64_MAX){
		if(uid>UINT32_MAX){errno=EINVAL;return -1;}
		route->uid=(uid_t)uid;route->set_uid=true;
	}
	if(gid!=UINT64_MAX){
		if(gid>UINT32_MAX||!script_identity_allowed(gid)){errno=EACCES;return -1;}
		route->gid=(gid_t)gid;route->set_gid=true;
	}
	if(!script_identity_allowed(route->uid)||!script_identity_allowed(route->gid)){
		errno=EACCES;return -1;
	}
	return 0;
}

static int parse_listener(const char*text,httpd_listen*listener){
	const char*colon;
	unsigned long port;
	char*end;
	if(!text||!*text||strlen(text)>=HTTPD_MAX_ADDRESS){errno=EINVAL;return -1;}
	if(text[0]=='['){
		const char*close=strchr(text,']');
		if(!close||close[1]!=':'){errno=EINVAL;return -1;}
		colon=close+1;
	}else{
		colon=strrchr(text,':');
		if(!colon){errno=EINVAL;return -1;}
	}
	errno=0;port=strtoul(colon+1,&end,10);
	if(errno||!*(colon+1)||*end||port<1||port>65535){errno=EINVAL;return -1;}
	listener->port=(uint16_t)port;
	if(colon==text){copy_string(listener->address,sizeof(listener->address),"0.0.0.0");}else
	if(text[0]=='['){
		size_t length=(size_t)(colon-text)-2U;
		if(length>=sizeof(listener->address)){errno=EINVAL;return -1;}
		memcpy(listener->address,text+1,length);listener->address[length]=0;
	}else{
		size_t length=(size_t)(colon-text);
		if(length>=sizeof(listener->address)){errno=EINVAL;return -1;}
		memcpy(listener->address,text,length);listener->address[length]=0;
	}
	return 0;
}

static int address_error(int error,int system_error){
	if(error==EAI_SYSTEM)return system_error?system_error:EIO;
	if(error==EAI_AGAIN)return EAGAIN;
	if(error==EAI_MEMORY)return ENOMEM;
	if(error==EAI_FAMILY||error==EAI_ADDRFAMILY)return EAFNOSUPPORT;
	if(error==EAI_SOCKTYPE)return EPROTONOSUPPORT;
	if(error==EAI_BADFLAGS||error==EAI_SERVICE)return EINVAL;
	if(error==EAI_FAIL)return EHOSTUNREACH;
	if(error==EAI_OVERFLOW)return EOVERFLOW;
	return EADDRNOTAVAIL;
}

static bool listener_address_equal(const struct sockaddr_storage*a,
	const struct sockaddr_storage*b){
	if(a->ss_family!=b->ss_family)return false;
	if(a->ss_family==AF_INET){
		const struct sockaddr_in*x=(const struct sockaddr_in*)a;
		const struct sockaddr_in*y=(const struct sockaddr_in*)b;
		return x->sin_port==y->sin_port&&x->sin_addr.s_addr==y->sin_addr.s_addr;
	}
	if(a->ss_family==AF_INET6){
		const struct sockaddr_in6*x=(const struct sockaddr_in6*)a;
		const struct sockaddr_in6*y=(const struct sockaddr_in6*)b;
		return x->sin6_port==y->sin6_port&&x->sin6_scope_id==y->sin6_scope_id&&
			!memcmp(&x->sin6_addr,&y->sin6_addr,sizeof(x->sin6_addr));
	}
	return false;
}

static bool listener_addresses_overlap(const struct sockaddr_storage*a,
	const struct sockaddr_storage*b){
	if(a->ss_family!=b->ss_family)return false;
	if(a->ss_family==AF_INET){
		const struct sockaddr_in*x=(const struct sockaddr_in*)a;
		const struct sockaddr_in*y=(const struct sockaddr_in*)b;
		return x->sin_port==y->sin_port&&
			(x->sin_addr.s_addr==INADDR_ANY||y->sin_addr.s_addr==INADDR_ANY||
			x->sin_addr.s_addr==y->sin_addr.s_addr);
	}
	if(a->ss_family==AF_INET6){
		const struct sockaddr_in6*x=(const struct sockaddr_in6*)a;
		const struct sockaddr_in6*y=(const struct sockaddr_in6*)b;
		return x->sin6_port==y->sin6_port&&
			(IN6_IS_ADDR_UNSPECIFIED(&x->sin6_addr)||
			 IN6_IS_ADDR_UNSPECIFIED(&y->sin6_addr)||
			 (x->sin6_scope_id==y->sin6_scope_id&&
			 !memcmp(&x->sin6_addr,&y->sin6_addr,sizeof(x->sin6_addr))));
	}
	return false;
}

static bool listeners_same_endpoint(const httpd_listen*a,const httpd_listen*b){
	if(a->port!=b->port||a->address_count!=b->address_count)return false;
	for(size_t i=0;i<a->address_count;i++){
		bool found=false;
		for(size_t j=0;j<b->address_count;j++)
			if(listener_address_equal(&a->addresses[i],&b->addresses[j])){
				found=true;break;
			}
		if(!found)return false;
	}
	return true;
}

static int listener_resolve(httpd_listen*endpoint){
	struct addrinfo hints={.ai_family=AF_UNSPEC,.ai_socktype=SOCK_STREAM,
		.ai_flags=AI_PASSIVE|AI_NUMERICSERV};
	struct addrinfo*result=NULL;
	char service[8];
	int error,system_error;
	snprintf(service,sizeof(service),"%u",endpoint->port);
	error=getaddrinfo(endpoint->address,service,&hints,&result);
	system_error=errno;
	if(error){errno=address_error(error,system_error);return -1;}
	for(struct addrinfo*address=result;address;address=address->ai_next){
		struct sockaddr_storage storage={0};
		bool duplicate=false;
		if((address->ai_family!=AF_INET&&address->ai_family!=AF_INET6)||
			address->ai_addrlen>sizeof(storage))continue;
		memcpy(&storage,address->ai_addr,address->ai_addrlen);
		for(size_t i=0;i<endpoint->address_count;i++)
			if(listener_address_equal(&storage,&endpoint->addresses[i])){
				duplicate=true;break;
			}
		if(duplicate)continue;
		if(endpoint->address_count>=HTTPD_MAX_LISTENER_ADDRS){
			freeaddrinfo(result);errno=E2BIG;return -1;
		}
		size_t index=endpoint->address_count++;
		endpoint->addresses[index]=storage;
		endpoint->address_lengths[index]=(socklen_t)address->ai_addrlen;
	}
	freeaddrinfo(result);
	if(!endpoint->address_count){errno=EADDRNOTAVAIL;return -1;}
	return 0;
}

static int listeners_resolve(httpd_config*config){
	for(size_t i=0;i<config->listener_count;i++){
		httpd_listen*endpoint=&config->listeners[i];
		if(listener_resolve(endpoint)<0)return -1;
		for(size_t j=0;j<i;j++){
			httpd_listen*previous=&config->listeners[j];
			if(previous->port!=endpoint->port)continue;
			for(size_t a=0;a<previous->address_count;a++)
				for(size_t b=0;b<endpoint->address_count;b++)
					if(listener_addresses_overlap(&previous->addresses[a],
						&endpoint->addresses[b])){errno=EADDRINUSE;return -1;}
		}
	}
	return 0;
}

static int parse_listeners(const ipcbus_value*value,httpd_config*config){
	if(!value)return 0;
	if(ipcbus_value_type(value)==IPCBUS_TYPE_STRING){
		if(config->listener_count>=HTTPD_MAX_LISTENERS)return -1;
		return parse_listener(ipcbus_value_as_string(value,NULL),&config->listeners[config->listener_count++]);
	}
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_ARRAY||
		ipcbus_value_count(value)>HTTPD_MAX_LISTENERS){errno=EINVAL;return -1;}
	for(size_t i=0;i<ipcbus_value_count(value);i++){
		const char*text=NULL;
		if(!text_value(ipcbus_value_at(value,i),&text,NULL)||
			parse_listener(text,&config->listeners[config->listener_count++])<0)return -1;
	}
	return 0;
}

static int add_routes(const ipcbus_value*value,httpd_config*config,const char*root){
	if(!value)return 0;
	if(ipcbus_value_type(value)==IPCBUS_TYPE_MAP){
		for(size_t i=0;i<ipcbus_value_count(value);i++){
			const char*key=ipcbus_value_key_at(value,i);
			if(config->route_count>=HTTPD_MAX_ROUTES||
				parse_route(ipcbus_value_get(value,key),NULL,&config->auth,false,
					&config->routes[config->route_count])<0)return -1;
			config->route_count++;
		}
		return 0;
	}
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_ARRAY){errno=EINVAL;return -1;}
	for(size_t i=0;i<ipcbus_value_count(value);i++){
		if(config->route_count>=HTTPD_MAX_ROUTES||
			parse_route(ipcbus_value_at(value,i),root,&config->auth,false,
				&config->routes[config->route_count])<0)return -1;
		config->route_count++;
	}
	return 0;
}

static int add_root_route(const ipcbus_value*root,httpd_config*config){
	if(!root)return 0;
	if(config->route_count>=HTTPD_MAX_ROUTES)return -1;
	if(ipcbus_value_type(root)==IPCBUS_TYPE_MAP)
		return parse_route(root,"/",&config->auth,true,
			&config->routes[config->route_count++]);
	const char*path=NULL;
	if(!text_value(root,&path,NULL)||!path_valid(path)){errno=EINVAL;return -1;}
	httpd_route*route=&config->routes[config->route_count];
	memset(route,0,sizeof(*route));
	copy_string(route->path,sizeof(route->path),path);
	route->is_static=true;route->prefix=true;
	copy_string(route->root,sizeof(route->root),path);
	route->auth=config->auth;
	if(!route->auth.enabled){errno=EACCES;return -1;}
	copy_string(route->methods[0],16,"GET");copy_string(route->methods[1],16,"HEAD");
	route->method_count=2;
	config->route_count++;
	return 0;
}

httpd_config*httpd_config_load(int bus){
	httpd_config*config;
	ipcbus_value*value=NULL;
	const char*mime;
	int saved;
	if(!(config=calloc(1,sizeof(*config))))return NULL;
	config->refs=1;
	config->max_connections=HTTPD_DEFAULT_CONNECTIONS;
	config->max_address_connections=HTTPD_DEFAULT_ADDRESS_CONNECTIONS;
	config->max_requests=HTTPD_DEFAULT_REQUESTS;
	config->max_request=HTTPD_DEFAULT_REQUEST;
	config->max_body=HTTPD_DEFAULT_BODY;
	config->max_header=HTTPD_DEFAULT_HEADER;
	config->max_metadata=HTTPD_DEFAULT_METADATA;
	config->max_chunks=HTTPD_DEFAULT_CHUNKS;
	config->max_trailers=HTTPD_DEFAULT_TRAILERS;
	config->max_response=HTTPD_DEFAULT_RESPONSE;
	config->header_count=HTTPD_MAX_HEADERS;
	config->timeout_ms=HTTPD_DEFAULT_TIMEOUT;
	config->keepalive_ms=HTTPD_DEFAULT_KEEPALIVE;
	config->write_timeout_ms=HTTPD_DEFAULT_TIMEOUT;
	config->write_total_timeout_ms=HTTPD_DEFAULT_WRITE_TOTAL;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,HTTPD_CONFIG_PATH,&value)<0){
		if(errno!=ENOENT){free(config);return NULL;}
		return config;
	}
#ifdef HTTPD_SELFTEST_CONFIG
	HTTPD_SELFTEST_CONFIG(value);
#endif
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;goto fail;}
	config->max_connections=(size_t)map_uint(value,"max_connections",config->max_connections);
	config->max_address_connections=(size_t)map_uint(value,"max_connections_per_address",
		config->max_address_connections);
	config->max_requests=(size_t)map_uint(value,"max_requests_per_connection",config->max_requests);
	config->max_request=(size_t)map_uint(value,"max_request_bytes",config->max_request);
	config->max_body=(size_t)map_uint(value,"max_body_bytes",config->max_body);
	config->max_header=(size_t)map_uint(value,"header_bytes",config->max_header);
	config->max_metadata=(size_t)map_uint(value,"metadata_bytes",config->max_metadata);
	config->max_chunks=(size_t)map_uint(value,"chunk_count",config->max_chunks);
	config->max_trailers=(size_t)map_uint(value,"trailer_count",config->max_trailers);
	config->header_count=(size_t)map_uint(value,"header_count",config->header_count);
	config->max_response=(size_t)map_uint(value,"max_response_bytes",config->max_response);
	config->timeout_ms=map_uint(value,"request_timeout_ms",config->timeout_ms);
	config->keepalive_ms=map_uint(value,"keepalive_timeout_ms",config->keepalive_ms);
	config->write_timeout_ms=map_uint(value,"write_timeout_ms",config->write_timeout_ms);
	config->write_total_timeout_ms=map_uint(value,"write_total_timeout_ms",
		config->write_total_timeout_ms);
	if(!config->max_connections||config->max_connections>HTTPD_MAX_CONNECTIONS||
		!config->max_address_connections||!config->max_requests||
		!config->max_request||!config->max_body||!config->max_header||
		!config->max_metadata||!config->max_chunks||!config->max_trailers||
		config->max_request>SIZE_MAX-config->max_header||
		!config->max_response||!config->header_count||config->header_count>HTTPD_MAX_HEADERS||
		!config->timeout_ms||!config->keepalive_ms||!config->write_timeout_ms||
		!config->write_total_timeout_ms){
		errno=EINVAL;goto fail;
	}
	if(parse_auth(map_value(value,"auth"),NULL,&config->auth)<0)goto fail;
	if(parse_listeners(map_value(value,"listen"),config)<0)goto fail;
	if(!config->listener_count){
		copy_string(config->listeners[0].address,
			sizeof(config->listeners[0].address),"127.0.0.1");
		config->listeners[0].port=HTTPD_DEFAULT_PORT;
		config->listener_count=1;
	}
	if(listeners_resolve(config)<0)goto fail;
	if(add_routes(map_value(value,"routes"),config,NULL)<0)goto fail;
	if(add_routes(map_value(value,"mounts"),config,NULL)<0)goto fail;
	if(add_root_route(map_value(value,"root"),config)<0)goto fail;
	for(size_t i=0;i<config->route_count;i++)for(size_t j=i+1;j<config->route_count;j++)
		if(!strcmp(config->routes[i].path,config->routes[j].path)&&
			config->routes[i].prefix==config->routes[j].prefix){errno=EINVAL;goto fail;}
	mime=map_string(value,"mime");
	if(mime&&gui_mime_database_load(&config->mime,mime)<0)goto fail;
	config->have_mime=mime!=NULL;
	for(size_t i=0;i<config->route_count;i++)
		if(config->routes[i].is_static&&!config->have_mime){errno=EINVAL;goto fail;}
	ipcbus_value_free(value);
	return config;
fail:
	saved=errno;
	ipcbus_value_free(value);httpd_config_unref(config);errno=saved;return NULL;
}

void httpd_config_ref(httpd_config*config){
	if(config)config->refs++;
}

void httpd_config_unref(httpd_config*config){
	if(!config||--config->refs)return;
	if(config->have_mime)gui_mime_database_clear(&config->mime);
	free(config);
}

static bool route_path_matches(const httpd_route*route,const char*path){
	size_t length;
	if(!strcmp(route->path,"/"))return route->prefix||!strcmp(path,"/");
	length=strlen(route->path);
	if(!strncmp(route->path,path,length)){
		if(!route->prefix)return path[length]==0;
		return path[length]==0||path[length]=='/'||route->path[length-1]=='/';
	}
	return false;
}

const httpd_route*httpd_route_find(
	const httpd_config*config,const char*path,const char*version,
	bool*path_matched
){
	const httpd_route*best=NULL;
	(void)version;
	if(path_matched)*path_matched=false;
	for(size_t i=0;i<config->route_count;i++){
		const httpd_route*route=&config->routes[i];
		if(!route_path_matches(route,path))continue;
		if(path_matched)*path_matched=true;
		if(!best||strlen(route->path)>strlen(best->path)||
			(strlen(route->path)==strlen(best->path)&&!route->prefix&&best->prefix))best=route;
	}
	return best;
}

bool httpd_route_allows(const httpd_route*route,const char*method){
	for(size_t i=0;i<route->method_count;i++)if(!strcmp(route->methods[i],method))return true;
	return false;
}

void httpd_config_log(const httpd_config*config,const char*what){
	if(!config)aux_log(AUX_LOG_WARN,"httpd","%s: no configuration",what);
	else aux_log(AUX_LOG_INFO,"httpd","%s: %zu listener(s), %zu route(s)",
		what,config->listener_count,config->route_count);
}

static const char*request_header(const httpd_request*request,const char*name){
	for(size_t i=0;i<request->header_count;i++)
		if(!strcasecmp(request->headers[i].name,name))return request->headers[i].value;
	return NULL;
}

static bool equal_secret(const unsigned char*a,size_t an,const unsigned char*b,size_t bn){
	size_t difference=an^bn;
	for(size_t i=0;i<an;i++)difference|=(size_t)(a[i]^(i<bn?b[i]:0));
	return difference==0;
}

static int base64_value(unsigned char c){
	if(c>='A'&&c<='Z')return c-'A';
	if(c>='a'&&c<='z')return c-'a'+26;
	if(c>='0'&&c<='9')return c-'0'+52;
	if(c=='+')return 62;
	if(c=='/')return 63;
	return -1;
}

static bool base64_decode(const char*text,unsigned char*out,size_t capacity,size_t*length){
	size_t used=0,digits=0,padding=0;
	unsigned value=0,bits=0;
	if(!text)return false;
	for(;*text;text++){
		int digit;
		if(*text=='='){
			for(;*text=='=';text++)padding++;
			if(*text||!digits||padding>2||(digits+padding)%4U)return false;
			break;
		}
		if((digit=base64_value((unsigned char)*text))<0)return false;
		digits++;
		value=(value<<6)|(unsigned)digit;bits+=6;
		if(bits>=8){
			bits-=8;
			if(used>=capacity)return false;
			out[used++]=(unsigned char)(value>>bits);
			value&=(1U<<bits)-1U;
		}
	}
	if(digits%4U==1U)return false;
	*length=used;
	return true;
}

static int secret_matches(int bus,const httpd_auth*auth,const char*tag,
	const char*value,size_t length,bool*match){
	conf_secret_buffer secret={0};
	*match=false;
	if(auth->secret[0]){
		if(!strcmp(auth->type,"basic")){
			if(conf_secret_verify(bus,auth->secret,tag,value,match)<0)return -1;
			return 0;
		}
		if(conf_secret_get(bus,auth->secret,&secret)<0)return -1;
		*match=secret.size&&length&&
			equal_secret(secret.data,secret.size,(const unsigned char*)value,length);
		conf_secret_free(&secret);
		return 0;
	}
	const char*expected=!strcmp(auth->type,"basic")?auth->password:auth->token;
	*match=*expected&&equal_secret((const unsigned char*)expected,strlen(expected),
		(const unsigned char*)value,length);
	return 0;
}

int httpd_route_authorized(
	int bus,const httpd_route*route,const httpd_auth*policy,
	const httpd_request*request,const char*tag,const char**challenge,bool*authorized
){
	const httpd_auth*auth=policy?:&route->auth;
	const char*value;
	bool match;
	*authorized=false;
	if(!auth->enabled){*authorized=true;return 0;}
	if(!strcmp(auth->type,"token")){
		if(challenge)*challenge="Bearer realm=\"httpd\"";
		value=request_header(request,"authorization");
		if(value&&!strncasecmp(value,"Bearer ",7))value+=7;
		else value=request_header(request,"x-auth-token");
		if(!value)return 0;
		if(secret_matches(bus,auth,tag,value,strlen(value),&match)<0)return -1;
		*authorized=match;return 0;
	}
	if(!strcmp(auth->type,"basic")){
		unsigned char decoded[HTTPD_MAX_AUTH*2+1];
		size_t length=0;
		const unsigned char*colon;
		if(challenge)*challenge="Basic realm=\"httpd\"";
		value=request_header(request,"authorization");
		if(!value||strncasecmp(value,"Basic ",6)||
			!base64_decode(value+6,decoded,sizeof(decoded)-1,&length))return 0;
		if(memchr(decoded,0,length))return 0;
		decoded[length]=0;
		colon=memchr(decoded,':',length);
		if(!colon)return 0;
		if(!equal_secret((const unsigned char*)auth->user,strlen(auth->user),decoded,
			(size_t)(colon-decoded)))return 0;
		if(secret_matches(bus,auth,tag,(const char*)colon+1,
			length-(size_t)(colon-decoded)-1,&match)<0)return -1;
		*authorized=match;return 0;
	}
	return 0;
}

static httpd_auth_client*auth_client_find(httpd_server*server,const char*address,
	uint64_t now,bool create){
	if(!server->auth_clients)return NULL;
	httpd_auth_client*oldest=&server->auth_clients[0],*empty=NULL;
	for(size_t i=0;i<HTTPD_AUTH_CLIENTS;i++){
		httpd_auth_client*client=&server->auth_clients[i];
		if(client->window&&now-client->window>=HTTPD_AUTH_WINDOW)
			*client=(httpd_auth_client){0};
		if(client->address[0]&&!strcmp(client->address,address))return client;
		if(!client->address[0]&&!empty)empty=client;
		if(client->window<oldest->window)oldest=client;
	}
	if(!create)return NULL;
	if(empty)return empty;
	*oldest=(httpd_auth_client){0};
	return oldest;
}

static bool auth_client_allowed(httpd_server*server,const char*address){
	httpd_auth_client*client=auth_client_find(server,address,monotonic_ms(),true);
	return client&&client->failures<HTTPD_AUTH_FAILURES;
}

static void auth_client_result(httpd_server*server,const char*address,bool success){
	httpd_auth_client*client=auth_client_find(server,address,monotonic_ms(),!success);
	if(!client)return;
	if(success){*client=(httpd_auth_client){0};return;}
	copy_string(client->address,sizeof(client->address),address);
	client->window=monotonic_ms();
	client->failures++;
}

static httpd_auth_budget*auth_budget_find(httpd_server*server,const char*secret,
	uint64_t now,bool create){
	httpd_auth_budget*oldest=&server->auth_budgets[0],*empty=NULL;
	if(!server->auth_budgets||!secret||!secret[0])return NULL;
	for(size_t i=0;i<HTTPD_AUTH_BUDGETS;i++){
		httpd_auth_budget*budget=&server->auth_budgets[i];
		if(budget->window&&now-budget->window>=HTTPD_AUTH_WINDOW)
			*budget=(httpd_auth_budget){0};
		if(budget->secret[0]&&!strcmp(budget->secret,secret))return budget;
		if(!budget->secret[0]&&!empty)empty=budget;
		if(budget->window<oldest->window)oldest=budget;
	}
	if(!create)return NULL;
	if(empty)return empty;
	*oldest=(httpd_auth_budget){0};
	return oldest;
}

static bool auth_budget_allowed(httpd_server*server,const httpd_auth*auth){
	httpd_auth_budget*budget;
	if(strcmp(auth->type,"basic")||!auth->secret[0])return true;
	budget=auth_budget_find(server,auth->secret,monotonic_ms(),false);
	return !budget||budget->failures<HTTPD_AUTH_VERIFY_BUDGET;
}

static void auth_budget_result(httpd_server*server,const httpd_auth*auth,bool success){
	httpd_auth_budget*budget;
	if(strcmp(auth->type,"basic")||!auth->secret[0])return;
	budget=auth_budget_find(server,auth->secret,monotonic_ms(),!success);
	if(!budget)return;
	if(success){*budget=(httpd_auth_budget){0};return;}
	if(!budget->secret[0])copy_string(budget->secret,sizeof(budget->secret),auth->secret);
	budget->window=monotonic_ms();
	budget->failures++;
}

static int digest_field(mbedtls_sha256_context*context,const void*data,size_t size){
	uint32_t length=(uint32_t)size;
	if(size>UINT32_MAX)return -1;
	if(mbedtls_sha256_update(context,(const unsigned char*)&length,sizeof(length))<0)return -1;
	return mbedtls_sha256_update(context,data,size);
}

static bool auth_digest(const httpd_auth*auth,const httpd_request*request,
	unsigned char digest[32]){
	const char*authorization=request_header(request,"authorization");
	const char*xauth=request_header(request,"x-auth-token");
	mbedtls_sha256_context context;
	int result=-1;
	if(mbedtls_sha256_starts(&context,0)<0)return false;
	if(digest_field(&context,auth->type,strlen(auth->type))<0||
		digest_field(&context,auth->user,strlen(auth->user))<0||
		digest_field(&context,auth->password,strlen(auth->password))<0||
		digest_field(&context,auth->token,strlen(auth->token))<0||
		digest_field(&context,auth->secret,strlen(auth->secret))<0||
		digest_field(&context,authorization?: "",authorization?strlen(authorization):0)<0||
		digest_field(&context,xauth?: "",xauth?strlen(xauth):0)<0)goto done;
	result=mbedtls_sha256_finish(&context,digest);
done:
	mbedtls_sha256_free(&context);
	return result==0;
}

static bool auth_cache_matches(const httpd_connection*connection,const httpd_auth*auth,
	const httpd_request*request){
	unsigned char digest[32];
	uint64_t now=monotonic_ms();
	return connection->auth_cached&&now-connection->auth_cached_at<HTTPD_AUTH_CACHE_TTL&&
		auth_digest(auth,request,digest)&&
		!memcmp(connection->auth_digest,digest,sizeof(digest));
}

static void auth_cache_store(httpd_connection*connection,const httpd_auth*auth,
	const httpd_request*request){
	connection->auth_cached=auth_digest(auth,request,connection->auth_digest);
	connection->auth_cached_at=connection->auth_cached?monotonic_ms():0;
}

static int hex_value(unsigned char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

static int percent_decode(const char*input,char*out,size_t capacity){
	size_t used=0;
	if(!input||!out||!capacity){errno=EINVAL;return -1;}
	while(*input){
		unsigned char c=(unsigned char)*input++;
		bool encoded=false;
		if(c=='%'){
			int high,low;
			if(!input[0]||!input[1]){errno=EINVAL;return -1;}
			high=hex_value((unsigned char)input[0]);low=hex_value((unsigned char)input[1]);
			if(high<0||low<0){errno=EINVAL;return -1;}
			c=(unsigned char)((high<<4)|low);input+=2;
			if(!c){errno=EINVAL;return -1;}
			encoded=true;
		}
		if(encoded&&(c=='/'||c=='\\')){errno=EINVAL;return -1;}
		if(c<0x20||c==0x7f||used+1>=capacity){errno=EINVAL;return -1;}
		out[used++]=(char)c;
	}
	out[used]=0;
	return 0;
}

static int normalize_path(const char*decoded,char*out,size_t capacity){
	size_t used=0;
	const char*part=decoded;
	bool trailing;
	if(!decoded||decoded[0]!='/'){errno=EINVAL;return -1;}
	trailing=decoded[1]&&decoded[strlen(decoded)-1]=='/';
	used=1;out[0]='/';out[1]=0;
	while(*part=='/')part++;
	while(*part){
		const char*end=strchr(part,'/');
		size_t length=end?(size_t)(end-part):strlen(part);
		if(length==0){
			/* empty segment */
		}else if((length==1&&part[0]=='.')||
			(length==2&&part[0]=='.'&&part[1]=='.')){
			errno=EINVAL;return -1;
		}else{
			if(used>1&&out[used-1]!='/')out[used++]='/';
			if(used+length>=capacity){errno=ENAMETOOLONG;return -1;}
			memcpy(out+used,part,length);used+=length;out[used]=0;
		}
		if(!end)break;
		part=end+1;while(*part=='/')part++;
	}
	if(used>1&&out[used-1]=='/')out[used-1]=0;
	if(trailing&&used>1&&used+1<capacity){out[used++]='/';out[used]=0;}
	return 0;
}

static int parse_target(const char*target,httpd_request*request){
	char decoded[HTTPD_MAX_PATH],path[HTTPD_MAX_PATH];
	const char*query=strchr(target,'?');
	size_t length=query?(size_t)(query-target):strlen(target);
	if(!length||length>=sizeof(decoded)||target[0]!='/'){errno=EINVAL;return -1;}
	memcpy(decoded,target,length);decoded[length]=0;
	if(percent_decode(decoded,path,sizeof(path))<0||normalize_path(path,request->path,sizeof(request->path))<0)
		return -1;
	return 0;
}

static int parse_request_line(char*line,httpd_request*request){
	char*first=strchr(line,' '),*second,*end;
	if(!first||first==line){errno=EINVAL;return -1;}
	*first++=0;
	while(*first==' ')first++;
	second=strchr(first,' ');
	if(!second||second==first){errno=EINVAL;return -1;}
	*second++=0;
	while(*second==' ')second++;
	end=second+strlen(second);
	while(end>second&&(end[-1]==' '||end[-1]=='\t'))*--end=0;
	if(strlen(line)>=sizeof(request->method)||strlen(first)>=sizeof(request->target)||
		(strcmp(second,"HTTP/1.1")&&strcmp(second,"HTTP/1.0"))){errno=EINVAL;return -1;}
	for(const unsigned char*p=(const unsigned char*)line;*p;p++)
		if(!isalnum(*p)&&!strchr("!#$%&'*+-.^_`|~",*p)){errno=EINVAL;return -1;}
	for(const unsigned char*p=(const unsigned char*)first;*p;p++)
		if(*p<=0x20||*p==0x7f){errno=EINVAL;return -1;}
	copy_string(request->method,sizeof(request->method),line);
	copy_string(request->target,sizeof(request->target),first);
	copy_string(request->version,sizeof(request->version),second+5);
	return parse_target(first,request);
}

static int parse_connection_tokens(const char*value,bool*close,bool*keepalive){
	const char*token=value;
	while(token&&*token){
		const char*end=strchr(token,',');
		size_t length=end?(size_t)(end-token):strlen(token);
		while(length&&(*token==' '||*token=='\t'))token++,length--;
		while(length&&(token[length-1]==' '||token[length-1]=='\t'))length--;
		if(length==5&&!strncasecmp(token,"close",5))*close=true;
		if(length==10&&!strncasecmp(token,"keep-alive",10))*keepalive=true;
		token=end?end+1:NULL;
	}
	return 0;
}

static int parse_header_block(char*block,httpd_request*request,size_t limit){
	char*line=block,*next;
	long long content_length=-1;
	bool chunked=false,transfer_encoding=false,host=false;
	bool connection_close=false,connection_keepalive=false;
	size_t lines=0;
	if(!(next=strstr(line,"\r\n"))){errno=EINVAL;return -1;}
	*next=0;
	if(parse_request_line(line,request)<0)return -1;
	line=next+2;
	while(*line){
		if(!(next=strstr(line,"\r\n"))){errno=EINVAL;return -1;}
		*next=0;
		if(!*line)break;
		if(lines>=limit){errno=EMSGSIZE;return -1;}
		lines++;
		if(*line==' '||*line=='\t'){errno=EINVAL;return -1;}
		char*colon=strchr(line,':');
		if(!colon||colon==line){errno=EINVAL;return -1;}
		*colon++=0;
		while(*colon==' '||*colon=='\t')colon++;
		char*end=colon+strlen(colon);
		while(end>colon&&(end[-1]==' '||end[-1]=='\t'))*--end=0;
		for(char*p=line;*p;p++)*p=(char)tolower((unsigned char)*p);
		if(request->header_count>=HTTPD_MAX_HEADERS||
			add_header(request->headers,&request->header_count,HTTPD_MAX_HEADERS,line,colon)<0)return -1;
		if(!strcmp(line,"content-length")){
			char*number_end;
			long long parsed;
			if(content_length>=0){errno=EINVAL;return -1;}
			if(!*colon||strspn(colon,"0123456789")!=strlen(colon)){errno=EINVAL;return -1;}
			errno=0;parsed=strtoll(colon,&number_end,10);
			if(errno||!*colon||*number_end||parsed<0){errno=EINVAL;return -1;}
			content_length=parsed;
		}else if(!strcmp(line,"transfer-encoding")){
			char*space=colon+strlen(colon);
			if(transfer_encoding){errno=EINVAL;return -1;}
			transfer_encoding=true;
			while(space>colon&&space[-1]==' ')space--;
			if(strncasecmp(colon,"chunked",7)||(size_t)(space-colon)!=7){errno=ENOTSUP;return -1;}
			chunked=true;
		}else if(!strcmp(line,"host")){
			if(host){errno=EINVAL;return -1;}
			host=true;
		}
		else if(!strcmp(line,"connection"))parse_connection_tokens(colon,&connection_close,&connection_keepalive);
		else if(!strcmp(line,"expect")&&!strcasecmp(colon,"100-continue"))request->expect_continue=true;
		line=next+2;
	}
	if(chunked&&content_length>=0){errno=EINVAL;return -1;}
	if(!strcmp(request->version,"1.1")&&!host){errno=EINVAL;return -1;}
	if(chunked&&strcmp(request->version,"1.1")){errno=EINVAL;return -1;}
	request->keepalive=!connection_close&&(!strcmp(request->version,"1.1")||connection_keepalive);
	request->head=!strcmp(request->method,"HEAD");
	if(chunked){request->body_length=SIZE_MAX;}else
	if(content_length>=0)request->body_length=(size_t)content_length;
	else request->body_length=0;
	return 0;
}

void httpd_free_request(httpd_request*request){
	if(!request)return;
	free(request->body);request->body=NULL;request->body_length=0;
}

static const char*status_reason(int status){
	switch(status){
	case 200:return "OK";
	case 204:return "No Content";
	case 206:return "Partial Content";
	case 301:return "Moved Permanently";
	case 304:return "Not Modified";
	case 400:return "Bad Request";
	case 401:return "Unauthorized";
	case 403:return "Forbidden";
	case 404:return "Not Found";
	case 405:return "Method Not Allowed";
	case 408:return "Request Timeout";
	case 413:return "Content Too Large";
	case 414:return "URI Too Long";
	case 416:return "Range Not Satisfiable";
	case 417:return "Expectation Failed";
	case 431:return "Request Header Fields Too Large";
	case 500:return "Internal Server Error";
	case 501:return "Not Implemented";
	case 503:return "Service Unavailable";
	case 504:return "Gateway Timeout";
	case 505:return "HTTP Version Not Supported";
	default:return "Error";
	}
}

static bool output_reserve(httpd_connection*connection,size_t size){
	unsigned char*next;
	size_t capacity=connection->output_capacity?:4096U;
	if(size<=connection->output_capacity)return true;
	while(capacity<size){
		if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return false;}
		capacity*=2U;
	}
	if(!(next=realloc(connection->output,capacity)))return false;
	connection->output=next;connection->output_capacity=capacity;
	return true;
}

static bool output_bytes(httpd_connection*connection,const void*data,size_t size){
	if(!size)return true;
	if(!output_reserve(connection,connection->output_length+size))return false;
	memcpy(connection->output+connection->output_length,data,size);
	connection->output_length+=size;
	return true;
}

static bool output_text(httpd_connection*connection,const char*text){
	return output_bytes(connection,text,strlen(text));
}

static bool output_format(httpd_connection*connection,const char*format,...){
	va_list ap,again;
	int length;
	bool result;
	va_start(ap,format);
	va_copy(again,ap);
	length=vsnprintf(NULL,0,format,ap);
	va_end(ap);
	if(length<0||!output_reserve(connection,connection->output_length+(size_t)length+1U)){
		va_end(again);return false;
	}
	result=vsnprintf((char*)connection->output+connection->output_length,
		connection->output_capacity-connection->output_length,format,again)>=0;
	va_end(again);
	if(result)connection->output_length+=(size_t)length;
	return result;
}

static void response_reset(httpd_response*response){
	if(response->body_fd>=0)close(response->body_fd);
	if(response->body_owned)free((void*)response->body);
	*response=(httpd_response){.status=200,.body_fd=-1};
}

static bool response_add(httpd_response*response,const char*name,const char*value){
	return add_header(response->headers,&response->header_count,HTTPD_MAX_HEADERS,name,value)==0;
}

static bool response_has(const httpd_response*response,const char*name){
	for(size_t i=0;i<response->header_count;i++)
		if(!strcasecmp(response->headers[i].name,name))return true;
	return false;
}

static bool response_build_head(
	httpd_connection*connection,const httpd_config*config,const httpd_route*route,
	const httpd_response*response
){
	connection->output_length=connection->output_offset=0;
	if(!output_format(connection,"HTTP/1.1 %d %s\r\n",response->status,status_reason(response->status))||
		!output_text(connection,"Server: nettools-httpd\r\n"))return false;
	if(!response->chunked&&response->status!=204&&response->status!=304&&
		!response_has(response,"Content-Length"))
		if(!output_format(connection,"Content-Length: %zu\r\n",response->body_length))return false;
	if(response->chunked&&!output_text(connection,"Transfer-Encoding: chunked\r\n"))return false;
	if(route){
		for(size_t i=0;i<route->header_count;i++)
			if(!response_has(response,route->headers[i].name)&&
				!output_format(connection,"%s: %s\r\n",route->headers[i].name,route->headers[i].value))return false;
		if(route->cors[0]&&!response_has(response,"Access-Control-Allow-Origin")&&
			!output_format(connection,"Access-Control-Allow-Origin: %s\r\n",route->cors))return false;
	}
	for(size_t i=0;i<response->header_count;i++)
		if(!output_format(connection,"%s: %s\r\n",response->headers[i].name,
			response->headers[i].value))return false;
	if(!output_text(connection,response->close?"Connection: close\r\n":"Connection: keep-alive\r\n")||
		!output_text(connection,"\r\n"))return false;
	(void)config;
	return true;
}

static void connection_prepare_response(httpd_connection*connection,const httpd_route*route){
	httpd_response*response=&connection->response;
	response->head=connection->request.head;
	response->close|=!connection->request.keepalive;
	if(response->status==204||response->status==304||response->head)response->chunked=false;
	if(strcmp(connection->request.version,"1.1"))response->chunked=false;
	if(response->chunked&&route&&!route->chunked)response->chunked=false;
	if(!response_build_head(connection,connection->config,route,response)){
		response_reset(response);
		response->status=500;response->head=false;response->chunked=false;response->close=true;
		response->body=(const unsigned char*)"internal error\n";response->body_length=15;
		connection->output_offset=connection->output_length=0;
		(void)response_build_head(connection,connection->config,NULL,response);
	}
	connection->body_sent=0;
	connection->state=CONN_WRITE;
	uint64_t now=monotonic_ms();
	connection->write_deadline=now+connection->config->write_timeout_ms;
	connection->write_total_deadline=now+connection->config->write_total_timeout_ms;
	aux_log(AUX_LOG_DEBUG,"httpd","%s \"%s %s HTTP/%s\" %d %zu",connection->remote,
		connection->request.method,connection->request.path,connection->request.version,
		response->status,response->body_length);
}

static void connection_error(httpd_connection*connection,int status,const char*message){
	httpd_response*response=&connection->response;
	response_reset(response);
	response->status=status;
	response->body=(const unsigned char*)(message?:status_reason(status));
	response->body_length=strlen((const char*)response->body);
	response->close=true;
	connection_prepare_response(connection,connection->active_route);
}

static bool copy_query_string(const httpd_request*request,char*out,size_t size){
	const char*query=strchr(request->target,'?');
	if(!query){out[0]=0;return true;}
	return copy_string(out,size,query+1);
}

static bool route_relative_path(const httpd_route*route,const char*path,char*out,size_t size){
	const char*relative;
	if(!strcmp(route->path,"/"))relative=path[0]=='/'?path+1:path;
	else{
		size_t length=strlen(route->path);
		if(strncmp(path,route->path,length))return false;
		relative=path+length;
		while(*relative=='/')relative++;
	}
	return copy_string(out,size,relative);
}

static int range_parse(const char*text,size_t length,size_t*start,size_t*end){
	char*number_end;
	unsigned long long first,last;
	if(!text||strncmp(text,"bytes=",6)||strchr(text,',')){errno=EINVAL;return -1;}
	text+=6;
	if(*text=='-'){
		text++;errno=0;last=strtoull(text,&number_end,10);
		if(errno||!*text||*number_end||!last||!length){errno=EINVAL;return -1;}
		if(last>length)last=length;
		*start=length-(size_t)last;*end=length-1;return 0;
	}
	errno=0;first=strtoull(text,&number_end,10);
	if(errno||number_end==text||*number_end!='-'||first>=length){errno=EINVAL;return -1;}
	text=number_end+1;
	if(!*text)last=length-1;
	else{
		errno=0;last=strtoull(text,&number_end,10);
		if(errno||*number_end||last<first){errno=EINVAL;return -1;}
		if(last>=length)last=length-1;
	}
	*start=(size_t)first;*end=(size_t)last;return 0;
}

static int open_relative(int directory,const char*relative){
	char part[256];
	const char*at=relative;
	int fd=dup(directory);
	if(fd<0)return -1;
	while(*at=='/')at++;
	while(*at){
		const char*end=strchr(at,'/');
		size_t length=end?(size_t)(end-at):strlen(at);
		int next;
		struct stat status;
		if(!length||(length==1&&at[0]=='.')||(length==2&&at[0]=='.'&&at[1]=='.')){
			close(fd);errno=EINVAL;return -1;
		}
		if(length>=sizeof(part)){close(fd);errno=ENAMETOOLONG;return -1;}
		memcpy(part,at,length);part[length]=0;
		next=openat(fd,part,O_PATH|O_CLOEXEC|O_NOFOLLOW);
		if(next<0){int error=errno;close(fd);errno=error;return -1;}
		if(fstat(next,&status)<0){
			int error=errno;close(next);close(fd);errno=error;return -1;
		}
		if(!end){
			if(S_ISREG(status.st_mode)){
				struct stat reopened;
				int opened=openat(fd,part,
					O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
				if(opened<0){
					int error=errno;close(next);close(fd);errno=error;return -1;
				}
				if(fstat(opened,&reopened)<0){
					int error=errno;close(opened);close(next);close(fd);errno=error;return -1;
				}
				if(!S_ISREG(reopened.st_mode)||
					reopened.st_dev!=status.st_dev||
					reopened.st_ino!=status.st_ino){
					close(opened);close(next);close(fd);errno=EACCES;return -1;
				}
				close(next);close(fd);return opened;
			}
			if(S_ISLNK(status.st_mode)){
				close(next);close(fd);errno=ENOENT;return -1;
			}
			if(!S_ISDIR(status.st_mode)){
				close(next);close(fd);errno=EACCES;return -1;
			}
			close(fd);return next;
		}
		if(!S_ISDIR(status.st_mode)){
			close(next);close(fd);errno=ENOTDIR;return -1;
		}
		close(fd);fd=next;
		at=end+1;while(*at=='/')at++;
	}
	return fd;
}

static bool index_path_valid(const char*path){
	const char*at=path;
	if(!path||!*path||path[0]=='/')return false;
	while(*at){
		const char*end=strchr(at,'/');
		size_t length=end?(size_t)(end-at):strlen(at);
		if(!length||(length==1&&at[0]=='.')||(length==2&&at[0]=='.'&&at[1]=='.'))return false;
		if(!end)break;
		at=end+1;
	}
	return true;
}

static __attribute__((noinline)) void static_response(
	httpd_connection*connection,const httpd_config*config,const httpd_route*route,
	const httpd_request*request
){
	char relative[HTTPD_MAX_PATH],location[HTTPD_MAX_PATH+2],mime_path[HTTPD_MAX_PATH];
	unsigned char sample[GUI_MIME_SAMPLE_MAX];
	const char*mime;
	struct stat status;
	httpd_response*response=&connection->response;
	int root_fd=-1,fd=-1,saved;
	bool index_used=false;
	(void)config;
	if(!route_relative_path(route,request->path,relative,sizeof(relative))||
		(route->index[0]&&!index_path_valid(route->index))||
		(root_fd=open(route->root,O_PATH|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0){
		connection_error(connection,404,"not found\n");return;
	}
	if(!relative[0]&&route->index[0]){
		copy_string(relative,sizeof(relative),route->index);index_used=true;
	}
	if(!relative[0]){if(root_fd>=0)close(root_fd);connection_error(connection,404,"not found\n");return;}
	fd=open_relative(root_fd,relative);
	if(fd<0){
		saved=errno;close(root_fd);
		connection_error(connection,saved==EACCES?403:404,saved==EACCES?"forbidden\n":"not found\n");return;
	}
	if(fstat(fd,&status)<0||(!S_ISREG(status.st_mode)&&!S_ISDIR(status.st_mode))){
		close(fd);close(root_fd);connection_error(connection,404,"not found\n");return;
	}
	if(S_ISDIR(status.st_mode)){
		if(request->path[strlen(request->path)-1]!='/'&&route->index[0]){
			if(snprintf(location,sizeof(location),"%s/%s%s",request->path,
				strchr(request->target,'?')?"?":"",
				strchr(request->target,'?')?strchr(request->target,'?')+1:"")>=
				(int)sizeof(location)){
				close(fd);close(root_fd);connection_error(connection,414,"URI too long\n");return;
			}
			close(fd);close(root_fd);
			response_reset(response);response->status=301;response->body_length=0;
			if(!response_add(response,"Location",location)){connection_error(connection,500,"internal error\n");return;}
			response->close=!request->keepalive;connection_prepare_response(connection,route);return;
		}
		if(!route->index[0]){
			close(fd);close(root_fd);connection_error(connection,404,"not found\n");return;
		}
		int index_fd=open_relative(fd,route->index);
		close(fd);fd=index_fd;
		if(fd<0||fstat(fd,&status)<0||!S_ISREG(status.st_mode)){
			if(fd>=0)close(fd);
			close(root_fd);connection_error(connection,404,"not found\n");return;
		}
	}
	if(index_used){
		if(snprintf(mime_path,sizeof(mime_path),"%s%s%s",request->path,
			request->path[strlen(request->path)-1]=='/'?"":"/",route->index)>=
			(int)sizeof(mime_path)){
			close(fd);close(root_fd);connection_error(connection,414,"URI too long\n");return;
		}
	}else copy_string(mime_path,sizeof(mime_path),request->path);
	close(root_fd);root_fd=-1;
	size_t sample_size=(size_t)status.st_size<sizeof(sample)?(size_t)status.st_size:sizeof(sample);
	ssize_t got=pread(fd,sample,sample_size,0);
	if(got<0)got=0;
	mime=gui_mime_detect(&config->mime,mime_path,sample,(size_t)got);
	if(!mime){
		mime="application/octet-stream";
	}
	response_reset(response);
	response->status=200;response->body_fd=fd;response->body_length=(size_t)status.st_size;
	if(!response_add(response,"Content-Type",mime)||!response_add(response,"Accept-Ranges","bytes")){
		response_reset(response);connection_error(connection,500,"internal error\n");return;
	}
	const char*range=request_header(request,"range");
	if(range){
		size_t start,end;
		if(range_parse(range,response->body_length,&start,&end)<0){
			char content_range[64];
			snprintf(content_range,sizeof(content_range),"bytes */%zu",response->body_length);
			response_reset(response);response->status=416;response->close=!request->keepalive;
			response->body=(const unsigned char*)"range not satisfiable\n";
			response->body_length=22;
			response_add(response,"Content-Range",content_range);
			connection_prepare_response(connection,route);return;
		}
		char content_range[128];
		snprintf(content_range,sizeof(content_range),"bytes %zu-%zu/%zu",start,end,response->body_length);
		response->status=206;response->body_offset=(off_t)start;response->body_length=end-start+1;
		response_add(response,"Content-Range",content_range);
	}
	response->close=!request->keepalive;
	if(response->body_fd>=0&&lseek(response->body_fd,response->body_offset,SEEK_SET)<0){
		saved=errno;response_reset(response);connection_error(connection,500,strerror(saved));return;
	}
	connection_prepare_response(connection,route);
}

static int query_decode(const char*text,char*out,size_t size){
	size_t used=0;
	if(!text)text="";
	while(*text){
		unsigned char c=(unsigned char)*text++;
		if(c=='&')break;
		if(c=='+')c=' ';
		else if(c=='%'){
			if(!text[0]||!text[1]){errno=EINVAL;return -1;}
			int high=hex_value((unsigned char)text[0]),low=hex_value((unsigned char)text[1]);
			if(high<0||low<0){errno=EINVAL;return -1;}
			c=(unsigned char)((high<<4)|low);text+=2;
		}
		if(!c||used+1>=size){errno=EINVAL;return -1;}
		out[used++]=(char)c;
	}
	out[used]=0;
	return 0;
}

__attribute__((noinline)) int httpd_request_value(
	const httpd_request*request,const char*route,const char*remote,
	ipcbus_value**out){
	ipcbus_value*root=ipcbus_value_map(),*headers=ipcbus_value_map(),*query=ipcbus_value_map();
	ipcbus_value*body=NULL;
	const char*query_string=strchr(request->target,'?');
	int result=-1,error;
	if(!root||!headers||!query)goto done;
	if(ipcbus_value_set(root,"method",ipcbus_value_string(request->method))<0||
		ipcbus_value_set(root,"path",ipcbus_value_string(request->path))<0||
		ipcbus_value_set(root,"target",ipcbus_value_string(request->target))<0||
		ipcbus_value_set(root,"version",ipcbus_value_string(request->version))<0||
		ipcbus_value_set(root,"route",ipcbus_value_string(route))<0||
		ipcbus_value_set(root,"remote",ipcbus_value_string(remote))<0||
		ipcbus_value_set(root,"query_string",ipcbus_value_string(query_string?query_string+1:""))<0)
		goto done;
	for(size_t i=0;i<request->header_count;i++){
		ipcbus_value*current=ipcbus_value_get(headers,request->headers[i].name);
		if(current){
			size_t old_length;
			const char*old=ipcbus_value_as_string(current,&old_length);
			size_t new_length=strlen(request->headers[i].value);
			char*joined=malloc(old_length+new_length+2);
			if(!joined)goto done;
			memcpy(joined,old,old_length);joined[old_length]=',';
			memcpy(joined+old_length+1,request->headers[i].value,new_length+1);
			ipcbus_value*value=ipcbus_value_string(joined);
			error=errno;free(joined);errno=error;
			if(!value||ipcbus_value_set(headers,request->headers[i].name,value)<0)goto done;
		}else if(ipcbus_value_set(headers,request->headers[i].name,
			ipcbus_value_string(request->headers[i].value))<0)goto done;
	}
	if(query_string&&query_string[1]){
		const char*part=query_string+1;
		while(*part){
			const char*end=strchr(part,'&');
			size_t length=end?(size_t)(end-part):strlen(part);
			char pair[HTTPD_MAX_PATH],key[HTTPD_MAX_PATH],value[HTTPD_MAX_PATH];
			if(length>=sizeof(pair)){errno=EINVAL;goto done;}
			memcpy(pair,part,length);pair[length]=0;
			char*equals=strchr(pair,'=');
			if(equals)*equals++=0;
			if(query_decode(pair,key,sizeof(key))<0||query_decode(equals?: "",value,sizeof(value))<0||
				ipcbus_value_set(query,key,ipcbus_value_string(value))<0)goto done;
			if(!end)break;
			part=end+1;
		}
	}
	if(request->body_length){
		body=ipcbus_value_stringn((const char*)request->body,request->body_length);
		if(!body)body=ipcbus_value_blob(request->body,request->body_length);
	}else body=ipcbus_value_string("");
	if(!body||ipcbus_value_set(root,"headers",headers)<0||ipcbus_value_set(root,"query",query)<0||
		ipcbus_value_set(root,"body",body)<0)goto done;
	headers=query=NULL;body=NULL;
	*out=root;root=NULL;result=0;
done:
	error=errno;
	ipcbus_value_free(root);ipcbus_value_free(headers);ipcbus_value_free(query);ipcbus_value_free(body);
	errno=error;
	return result;
}

static bool response_body_copy(const ipcbus_value*value,httpd_response*response){
	size_t length;
	const void*body=NULL;
	ipcbus_type type=ipcbus_value_type(value);
	if(type==IPCBUS_TYPE_NULL||!value)return true;
	if(type==IPCBUS_TYPE_STRING)body=ipcbus_value_as_string(value,&length);
	else if(type==IPCBUS_TYPE_BLOB)body=ipcbus_value_as_blob(value,&length);
	else{errno=EINVAL;return false;}
	if(!body&&length){errno=EINVAL;return false;}
	if(length){
		unsigned char*copy=malloc(length);
		if(!copy)return false;
		memcpy(copy,body,length);response->body=copy;response->body_owned=true;
	}
	response->body_length=length;
	return true;
}

static bool script_response(
	httpd_connection*connection,const httpd_route*route,ipcbus_value*value
){
	httpd_response*response=&connection->response;
	const ipcbus_value*headers,*body;
	int64_t status=200;
	if(!value||ipcbus_value_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;return false;}
	const ipcbus_value*field=ipcbus_value_get(value,"status");
	if(field&&(!ipcbus_value_as_int(field,&status)||status<200||status>599)){errno=EINVAL;return false;}
	response_reset(response);response->status=(int)status;
	headers=ipcbus_value_get(value,"headers");
	if(headers&&ipcbus_value_type(headers)!=IPCBUS_TYPE_MAP){errno=EINVAL;return false;}
	if(headers)for(size_t i=0;i<ipcbus_value_count(headers);i++){
		const char*name=ipcbus_value_key_at(headers,i),*text=NULL;
		size_t length;
		if(!text_value(ipcbus_value_get(headers,name),&text,&length)){errno=EINVAL;return false;}
		if(!strcasecmp(name,"content-length")||!strcasecmp(name,"transfer-encoding")||
			!strcasecmp(name,"connection")||!strcasecmp(name,"server"))continue;
		if(!response_add(response,name,text))return false;
	}
	body=ipcbus_value_get(value,"body");
	if(body&&!response_body_copy(body,response))return false;
	if(response->status==204||response->status==304){
		if(response->body_owned)free((void*)response->body);
		response->body=NULL;response->body_length=0;response->body_owned=false;
	}
	if(response->body_length>route->max_response){errno=EFBIG;return false;}
	response->chunked=route->chunked;
	response->close|=!connection->request.keepalive;
	return true;
}

static void dispatch_response(httpd_connection*connection){
	const httpd_route*route=connection->active_route;
	char query[HTTPD_MAX_PATH];
	ipcbus_value*value=NULL;
	int error;
	HTTPD_SELFTEST_DISPATCH(connection);
	if(!route){
		connection_error(connection,404,"not found\n");return;
	}
	if(route->is_static){static_response(connection,connection->config,route,&connection->request);return;}
	if(!copy_query_string(&connection->request,query,sizeof(query))){
		connection_error(connection,414,"URI too long\n");return;
	}
	uint64_t deadline=monotonic_ms()+route->timeout_ms;
	int script_result=httpd_script(route,connection->config,&connection->request,query,
		connection->remote,&value,&deadline);
	if(script_result<0){
		error=errno;
		connection->response.chunked=false;
		int status=error==ETIMEDOUT?504:error==EPERM?403:error==EOPNOTSUPP?501:500;
		const char*message=error==ETIMEDOUT?"script timed out\n":
			error==EPERM?"script forbidden\n":error==EOPNOTSUPP?"script unsupported\n":
			"script failed\n";
		connection_error(connection,status,message);
		aux_log(AUX_LOG_WARN,"httpd","script %s: %s",route->file,strerror(error));
		return;
	}
	if(!script_response(connection,route,value)){
		ipcbus_value_free(value);connection_error(connection,500,"invalid script response\n");return;
	}
	ipcbus_value_free(value);
	connection_prepare_response(connection,route);
}

static bool connection_preflight(httpd_connection*connection,httpd_server*server){
	const httpd_route*route;
	bool matched=false;
	const char*challenge=NULL;
	route=httpd_route_find(connection->config,connection->request.path,
		connection->request.version,&matched);
	if(!route){connection_error(connection,404,"not found\n");return false;}
	connection->active_route=route;
	bool authorized=true;
	if(route->auth.enabled){
		if(route->auth.secret[0]&&
			auth_cache_matches(connection,&route->auth,&connection->request))
			authorized=true;
		else{
			authorized=auth_client_allowed(server,connection->client);
			if(authorized&&!auth_budget_allowed(server,&route->auth))
				authorized=false;
			else if(authorized){
				if(httpd_route_authorized(server->bus,route,NULL,&connection->request,
					connection->client,&challenge,&authorized)<0)
					authorized=false;
				auth_budget_result(server,&route->auth,authorized);
			}
			auth_client_result(server,connection->client,authorized);
			if(authorized&&route->auth.secret[0])
				auth_cache_store(connection,&route->auth,&connection->request);
		}
	}
	if(!authorized){
		connection->request.keepalive=false;
		response_reset(&connection->response);connection->response.status=401;
		if(challenge)response_add(&connection->response,"WWW-Authenticate",challenge);
		connection->response.body=(const unsigned char*)"unauthorized\n";
		connection->response.body_length=13;connection->response.close=true;
		connection_prepare_response(connection,route);return false;
	}
	char methods[HTTPD_MAX_METHODS*17];
	size_t used=0;methods[0]=0;
	for(size_t i=0;i<route->method_count;i++)
		used+=(size_t)snprintf(methods+used,sizeof(methods)-used,"%s%s",
			i?", ":"",route->methods[i]);
	if(route->cors[0]&&!strcmp(connection->request.method,"OPTIONS")){
		connection->request.keepalive=false;
		response_reset(&connection->response);connection->response.status=204;
		connection->response.close=true;
		response_add(&connection->response,"Access-Control-Allow-Methods",methods);
		connection_prepare_response(connection,route);return false;
	}
	if(!httpd_route_allows(route,connection->request.method)){
		connection->request.keepalive=false;
		response_reset(&connection->response);connection->response.status=405;
		response_add(&connection->response,"Allow",methods);
		connection->response.body=(const unsigned char*)"method not allowed\n";
		connection->response.body_length=19;connection->response.close=true;
		connection_prepare_response(connection,route);return false;
	}
	return true;
}

static bool input_reserve(httpd_connection*connection,size_t size){
	unsigned char*next;
	size_t capacity=connection->input_capacity?:4096U;
	if(size<=connection->input_capacity)return true;
	while(capacity<size){
		if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return false;}
		capacity*=2U;
	}
	if(!(next=realloc(connection->input,capacity)))return false;
	connection->input=next;connection->input_capacity=capacity;
	return true;
}

static bool body_append(httpd_connection*connection,const void*data,size_t size){
	unsigned char*next;
	if(!size)return true;
	if(size>connection->config->max_body-connection->body_used){errno=EFBIG;return false;}
	if(!(next=realloc(connection->request.body,connection->body_used+size+1)))return false;
	connection->request.body=next;
	memcpy(next+connection->body_used,data,size);
	connection->body_used+=size;next[connection->body_used]=0;
	return true;
}

static bool metadata_add(httpd_connection*connection,size_t size){
	if(size>connection->config->max_metadata-connection->metadata_used){
		errno=EFBIG;return false;
	}
	connection->metadata_used+=size;
	return true;
}

static int connection_parse_header(httpd_connection*connection,httpd_server*server){
	unsigned char*end;
	size_t available=connection->input_length-connection->input_offset;
	if(available>connection->config->max_header&&(end=memmem(connection->input+connection->input_offset,
		available,"\r\n\r\n",4))==NULL){errno=EMSGSIZE;return -1;}
	end=memmem(connection->input+connection->input_offset,available,"\r\n\r\n",4);
	if(!end)return 0;
	size_t length=(size_t)(end-(connection->input+connection->input_offset))+4;
	char*block=malloc(length+1);
	if(!block){errno=ENOMEM;return -1;}
	memcpy(block,connection->input+connection->input_offset,length);block[length]=0;
	connection->input_offset+=length;
	if(length>connection->config->max_header){
		free(block);errno=EMSGSIZE;return -1;
	}
	if(memchr(block,0,length)){free(block);errno=EINVAL;return -1;}
	if(parse_header_block(block,&connection->request,connection->config->header_count)<0){
		free(block);return -1;
	}
	free(block);
	connection->header_deadline=connection->keepalive_deadline=0;
	if(!connection_preflight(connection,server))return 1;
	if(connection->request.body_length==SIZE_MAX){
		connection->chunked_input=true;connection->request.body_length=0;
		connection->body_deadline=monotonic_ms()+connection->config->timeout_ms;
		connection->next_state=CONN_BODY_CHUNK_SIZE;
	}else if(connection->request.body_length){
		if(connection->request.body_length>connection->config->max_body){errno=EFBIG;return -1;}
		connection->body_expected=connection->request.body_length;
		connection->body_deadline=monotonic_ms()+connection->config->timeout_ms;
		connection->next_state=CONN_BODY_FIXED;
		HTTPD_SELFTEST_BODY_WAIT(connection);
	}else{
		connection->state=CONN_DISPATCH;
		return 1;
	}
	if(connection->request.expect_continue&&!strcmp(connection->request.version,"1.1")){
		connection->output_length=connection->output_offset=0;
		if(!output_text(connection,"HTTP/1.1 100 Continue\r\n\r\n"))return -1;
		connection->state=CONN_CONTINUE;
		connection->write_deadline=monotonic_ms()+connection->config->write_timeout_ms;
		connection->write_total_deadline=0;
	}else connection->state=connection->next_state;
	return 1;
}

static bool token_bytes(const unsigned char*text,size_t length){
	if(!length)return false;
	for(size_t i=0;i<length;i++)
		if(!token_character(text[i]))return false;
	return true;
}

static bool chunk_extensions_valid(const unsigned char*text,size_t length){
	size_t at=0;
	while(at<length){
		while(at<length&&(text[at]==' '||text[at]=='\t'))at++;
		if(at>=length||text[at++]!=';')return false;
		while(at<length&&(text[at]==' '||text[at]=='\t'))at++;
		size_t start=at;
		while(at<length&&token_character(text[at]))at++;
		if(!token_bytes(text+start,at-start))return false;
		while(at<length&&(text[at]==' '||text[at]=='\t'))at++;
		if(at<length&&text[at]=='='){
			at++;
			while(at<length&&(text[at]==' '||text[at]=='\t'))at++;
			if(at<length&&text[at]=='"'){
				bool closed=false;
				for(at++;at<length;at++){
					if(text[at]=='\\'){
						if(++at>=length||text[at]<0x20||text[at]==0x7f)return false;
					}else if(text[at]=='"'){at++;closed=true;break;}
					else if(text[at]<0x20&&text[at]!='\t')return false;
					else if(text[at]==0x7f)return false;
				}
				if(!closed)return false;
			}else{
				start=at;
				while(at<length&&token_character(text[at]))at++;
				if(!token_bytes(text+start,at-start))return false;
			}
			while(at<length&&(text[at]==' '||text[at]=='\t'))at++;
		}
		if(at<length&&text[at]!=';')return false;
	}
	return true;
}

static bool trailer_line_valid(const unsigned char*line,size_t length){
	const unsigned char*colon=memchr(line,':',length);
	if(!colon||colon==line||line[0]==' '||line[0]=='\t')return false;
	size_t name_length=(size_t)(colon-line);
	if(!token_bytes(line,name_length))return false;
	for(size_t i=name_length+1;i<length;i++)
		if(line[i]==0x7f||(line[i]<0x20&&line[i]!='\t'))return false;
	static const char*const forbidden[]={
		"connection","content-length","expect","host","te","trailer","transfer-encoding","upgrade"
	};
	for(size_t i=0;i<sizeof(forbidden)/sizeof(*forbidden);i++){
		size_t size=strlen(forbidden[i]);
		if(name_length==size&&!strncasecmp((const char*)line,forbidden[i],size))return false;
	}
	return true;
}

static int connection_chunk_size(httpd_connection*connection){
	size_t available=connection->input_length-connection->input_offset;
	unsigned char*line=memmem(connection->input+connection->input_offset,available,"\r\n",2);
	if(!line){
		if(available>128){errno=EMSGSIZE;return -1;}
		return 0;
	}
	size_t length=(size_t)(line-(connection->input+connection->input_offset)),digits=0;
	unsigned long long size=0;
	const unsigned char*text=connection->input+connection->input_offset;
	if(length>128){errno=EMSGSIZE;return -1;}
	for(size_t i=0;i<length&&text[i]!=';';i++){
		int digit=hex_value(text[i]);
		if(digit<0){errno=EINVAL;return -1;}
		if(size>(UINT64_MAX-15U)/16U){errno=EFBIG;return -1;}
		size=size*16U+(unsigned)digit;digits++;
	}
	if(!digits){errno=EINVAL;return -1;}
	if(digits<length&&!chunk_extensions_valid(text+digits,length-digits)){
		errno=EINVAL;return -1;
	}
	if(connection->chunk_count++>=connection->config->max_chunks){errno=E2BIG;return -1;}
	if(size>connection->config->max_body-connection->body_used){errno=EFBIG;return -1;}
	size_t wire=(size_t)(line-(connection->input+connection->input_offset))+2U;
	if(!metadata_add(connection,wire))return -1;
	connection->input_offset+=wire;
	connection->chunk_left=(size_t)size;connection->chunk_total+=connection->chunk_left;
	connection->state=size?CONN_BODY_CHUNK_DATA:CONN_BODY_TRAILERS;
	return 1;
}

static int trailers_validate(httpd_connection*connection,const unsigned char*data,size_t size){
	size_t at=0,count=0;
	if(size>connection->config->max_metadata-connection->metadata_used){errno=EFBIG;return -1;}
	while(at<size){
		const unsigned char*end=memmem(data+at,size-at,"\r\n",2);
		size_t line;
		if(!end){errno=EINVAL;return -1;}
		line=(size_t)(end-(data+at));
		if(!line){
			if(at+2U!=size){errno=EINVAL;return -1;}
			at=size;break;
		}
		if(!trailer_line_valid(data+at,line)){errno=EINVAL;return -1;}
		if(++count>connection->config->max_trailers){errno=EMSGSIZE;return -1;}
		at+=(size_t)(end-(data+at))+2U;
	}
	if(at!=size){errno=EINVAL;return -1;}
	connection->metadata_used+=size;
	return 0;
}

static int connection_advance(httpd_connection*connection,httpd_server*server){
	for(;;){
		size_t available=connection->input_length-connection->input_offset;
		switch(connection->state){
		case CONN_HEADER:{
			int parsed=connection_parse_header(connection,server);
			if(parsed<0)return -1;
			if(!parsed)return 0;
			break;
		}
		case CONN_CONTINUE:return 0;
		case CONN_WRITE:case CONN_CLOSE:return 0;
		case CONN_BODY_FIXED:{
			size_t take=connection->body_expected-connection->body_used;
			if(take>available)take=available;
			if(take){
				if(!body_append(connection,connection->input+connection->input_offset,take))return -1;
				connection->input_offset+=take;
			}
			if(connection->body_used==connection->body_expected)connection->state=CONN_DISPATCH;
			else return 0;
			break;
		}
		case CONN_BODY_CHUNK_SIZE:{
			int parsed=connection_chunk_size(connection);
			if(parsed<0)return -1;
			if(!parsed)return 0;
			break;
		}
		case CONN_BODY_CHUNK_DATA:{
			size_t take=connection->chunk_left;
			if(take>available)take=available;
			if(take){
				if(!body_append(connection,connection->input+connection->input_offset,take))return -1;
				connection->input_offset+=take;connection->chunk_left-=take;
			}
			if(connection->chunk_left)return 0;
			connection->state=CONN_BODY_CHUNK_END;
			break;
		}
		case CONN_BODY_CHUNK_END:
			if(available<2)return 0;
			if(connection->input[connection->input_offset]!='\r'||
				connection->input[connection->input_offset+1]!='\n'){errno=EINVAL;return -1;}
			if(!metadata_add(connection,2))return -1;
			connection->input_offset+=2;connection->state=CONN_BODY_CHUNK_SIZE;
			break;
		case CONN_BODY_TRAILERS:
			if(available>=2&&connection->input[connection->input_offset]=='\r'&&
				connection->input[connection->input_offset+1]=='\n'){
				connection->input_offset+=2;connection->state=CONN_DISPATCH;break;
			}
			unsigned char*tail=memmem(connection->input+connection->input_offset,available,"\r\n\r\n",4);
			if(!tail){
				if(available>connection->config->max_metadata-connection->metadata_used){
					errno=EFBIG;return -1;
				}
				return 0;
			}
			size_t size=(size_t)(tail-(connection->input+connection->input_offset))+4U;
			if(trailers_validate(connection,connection->input+connection->input_offset,size)<0)
				return -1;
			connection->input_offset=(size_t)(tail-connection->input)+4;
			connection->state=CONN_DISPATCH;
			break;
		case CONN_DISPATCH:
			connection->request.body_length=connection->body_used;
			dispatch_response(connection);
			return 0;
		default:return -1;
		}
	}
}

static int request_error_status(int error){
	switch(error){
	case EFBIG:case E2BIG:return 413;
	case EMSGSIZE:return 431;
	case ENOTSUP:return 501;
	default:return 400;
	}
}

static ssize_t plain_read(httpd_connection*connection,void*buffer,size_t size){
	(void)connection->transport_state;
	return read(connection->fd,buffer,size);
}

static ssize_t plain_write(httpd_connection*connection,const void*buffer,size_t size){
	(void)connection->transport_state;
	return write(connection->fd,buffer,size);
}

static __attribute__((noinline)) bool connection_read(
	httpd_connection*connection,httpd_server*server
){
	for(;;){
		ssize_t got=connection->transport_read(connection,connection->read_buffer,
			sizeof(connection->read_buffer));
		if(got>0){
			if(connection->state==CONN_HEADER&&connection->keepalive_deadline){
				connection->keepalive_deadline=0;
				connection->header_deadline=monotonic_ms()+connection->config->timeout_ms;
			}
			size_t limit=connection->config->max_request+connection->config->max_header;
			if(connection->input_length>limit||(size_t)got>limit-connection->input_length){
				errno=EFBIG;return false;
			}
			if(!input_reserve(connection,connection->input_length+(size_t)got))return false;
			memcpy(connection->input+connection->input_length,
				connection->read_buffer,(size_t)got);
			connection->input_length+=(size_t)got;
			continue;
		}
		if(got==0){connection->eof=true;break;}
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK)break;
		return false;
	}
	int advanced=connection_advance(connection,server);
	if(advanced<0){
		int error=errno?:EINVAL;
		connection_error(connection,request_error_status(error),"bad request\n");
	}else if(connection->eof&&connection->state!=CONN_WRITE&&connection->state!=CONN_CLOSE){
		connection_error(connection,400,"incomplete request\n");
	}
	return true;
}

static bool connection_queue_body(httpd_connection*connection){
	httpd_response*response=&connection->response;
	size_t left=response->body_length-connection->body_sent;
	size_t sent;
	if(!left)return true;
	size_t take=left<16384U?left:16384U;
	if(response->body_fd>=0){
		if(!output_reserve(connection,take))return false;
		ssize_t got=read(response->body_fd,connection->output,take);
		if(got<=0){if(!got)errno=EIO;return false;}
		connection->output_length=(size_t)got;
		sent=(size_t)got;
	}else{
		if(response->chunked){
			char prefix[32];
			int length=snprintf(prefix,sizeof(prefix),"%zx\r\n",take);
			if(length<0||!output_reserve(connection,(size_t)length+take+2U))return false;
			memcpy(connection->output,prefix,(size_t)length);
			memcpy(connection->output+length,response->body+connection->body_sent,take);
			memcpy(connection->output+length+take,"\r\n",2);
			connection->output_length=(size_t)length+take+2U;
		}else{
			if(!output_reserve(connection,take))return false;
			memcpy(connection->output,response->body+connection->body_sent,take);
			connection->output_length=take;
		}
		sent=take;
	}
	connection->output_offset=0;connection->body_sent+=sent;
	return true;
}

static void connection_finish(httpd_connection*connection,httpd_server*server){
	(void)server;
	response_reset(&connection->response);
	httpd_free_request(&connection->request);
	memset(&connection->request,0,sizeof(connection->request));
	connection->input_length-=connection->input_offset;
	if(connection->input_length)
		memmove(connection->input,connection->input+connection->input_offset,
			connection->input_length);
	connection->input_offset=0;
	connection->body_used=connection->body_expected=connection->chunk_left=connection->chunk_total=0;
	connection->chunk_count=connection->metadata_used=0;
	connection->chunked_input=false;connection->eof=false;
	connection->active_route=NULL;
	connection->state=CONN_HEADER;
	connection->header_deadline=connection->body_deadline=connection->write_deadline=
		connection->write_total_deadline=0;
	connection->keepalive_deadline=monotonic_ms()+connection->config->keepalive_ms;
}

static bool connection_write(httpd_connection*connection,httpd_server*server,bool retry_expired){
	httpd_response*response=&connection->response;
	bool retried=false;
	for(;;){
		uint64_t now=monotonic_ms();
		bool expired=(connection->write_deadline&&now>=connection->write_deadline)||
			(connection->state==CONN_WRITE&&connection->write_total_deadline&&
			now>=connection->write_total_deadline);
		if(expired&&(!retry_expired||retried)){
			errno=ETIMEDOUT;return false;
		}
		if(retry_expired&&retried)return true;
		if(connection->output_offset<connection->output_length){
			if(expired)retried=true;
			ssize_t sent=connection->transport_write(connection,
				connection->output+connection->output_offset,
				connection->output_length-connection->output_offset);
			if(sent>0){
				connection->output_offset+=(size_t)sent;
				connection->write_deadline=monotonic_ms()+connection->config->write_timeout_ms;
				if(retry_expired&&retried)return true;
				if(connection->output_offset<connection->output_length)return true;
				continue;
			}
			if(sent<0&&errno==EINTR)continue;
			if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return true;
			return false;
		}
		connection->output_offset=connection->output_length=0;
		if(connection->state==CONN_CONTINUE){
			connection->state=connection->next_state;
			connection->next_state=0;connection->write_deadline=0;
			if(connection->input_offset<connection->input_length){
				int advanced=connection_advance(connection,server);
				if(advanced<0){
					int error=errno?:EINVAL;
					connection_error(connection,request_error_status(error),"bad request\n");
				}
			}
			if(connection->state==CONN_WRITE)continue;
			return true;
		}
		if(response->head||!response->body_length||connection->body_sent>=response->body_length){
			if(response->chunked&&!response->head){
				if(!output_text(connection,"0\r\n\r\n"))return false;
				response->chunked=false;
			}
			if(connection->output_length)continue;
			connection->body_sent=response->body_length;
			if(response->close||!connection->request.keepalive){
				HTTPD_SELFTEST_SERVED(connection);
				connection->state=CONN_CLOSE;return true;
			}
			connection->request_count++;
			if(connection->request_count>=connection->config->max_requests){
				connection->state=CONN_CLOSE;return true;
			}
			connection_finish(connection,server);
			if(connection->input_offset<connection->input_length){
				int advanced=connection_advance(connection,server);
				if(advanced<0){
					int error=errno?:EINVAL;
					connection_error(connection,request_error_status(error),"bad request\n");
				}
			}
			return true;
		}
		if(!connection_queue_body(connection))return false;
	}
}

static void connection_close(httpd_connection*connection){
	if(!connection)return;
	if(connection->fd>=0)close(connection->fd);
	response_reset(&connection->response);
	httpd_free_request(&connection->request);
	httpd_config_unref(connection->config);
	free(connection->input);free(connection->output);free(connection);
}

/*
 * Bind a listener without starting it.  A bound socket does not accept
 * connections, so a staged listener stays invisible until every endpoint of
 * a replacement configuration is bound successfully.
 */
static bool listener_bind_address(const struct sockaddr_storage*address,
	socklen_t address_length,int*fd){
	int one=1,socket_fd=socket(address->ss_family,SOCK_STREAM|SOCK_CLOEXEC,0),flags;
	if(socket_fd<0)return false;
	setsockopt(socket_fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
	if(address->ss_family==AF_INET6)setsockopt(socket_fd,IPPROTO_IPV6,IPV6_V6ONLY,&one,sizeof(one));
	if(bind(socket_fd,(const struct sockaddr*)address,address_length)<0||
		(flags=fcntl(socket_fd,F_GETFL))<0||fcntl(socket_fd,F_SETFL,flags|O_NONBLOCK)<0){
		int error=errno;
		close(socket_fd);errno=error;return false;
	}
	*fd=socket_fd;return true;
}

static bool listener_bind(const httpd_listen*endpoint,int*fd,
	struct sockaddr_storage*bound_address,socklen_t*bound_length){
	int error=0;
	for(size_t i=0;i<endpoint->address_count;i++){
		const struct sockaddr_storage*address=&endpoint->addresses[i];
		if(!listener_bind_address(address,endpoint->address_lengths[i],fd)){
			error=errno;continue;
		}
		*bound_address=*address;
		*bound_length=endpoint->address_lengths[i];
		return true;
	}
	errno=error?error:EADDRNOTAVAIL;return false;
}

/* Start accepting connections on a listener that was bound earlier. */
static bool listener_start(int fd){
	return listen(fd,64)==0;
}

static void listeners_close(int*listeners,size_t count){
	for(size_t i=0;i<count;i++){
		close(listeners[i]);listeners[i]=-1;
	}
}

static void server_listeners_close(httpd_server*server){
	listeners_close(server->listeners,server->listener_count);
	server->listener_count=0;
}

static bool listener_endpoint_has_address(const httpd_listen*endpoint,
	const struct sockaddr_storage*address){
	for(size_t i=0;i<endpoint->address_count;i++)
		if(listener_address_equal(&endpoint->addresses[i],address))return true;
	return false;
}

static bool listener_endpoint_overlaps_address(const httpd_listen*endpoint,
	const struct sockaddr_storage*address){
	for(size_t i=0;i<endpoint->address_count;i++)
		if(listener_addresses_overlap(&endpoint->addresses[i],address))return true;
	return false;
}

static void listeners_reopen_rollback(httpd_server*server,int*staged,
	const bool*opened,const bool*retired,int error){
	bool restored=true;
	for(size_t i=0;i<HTTPD_MAX_LISTENERS;i++)if(opened[i])close(staged[i]);
	for(size_t i=0;i<server->listener_count;i++)if(retired[i]){
		int fd=-1;
		if(HTTPD_SELFTEST_LISTENER_RESTORE_FAIL(i)){
			errno=EADDRINUSE;
		}else if(!listener_bind_address(&server->listener_addresses[i],
			server->listener_address_lengths[i],&fd)||!listener_start(fd)){
			int restore_error=errno;
			if(fd>=0)close(fd);
			aux_log(AUX_LOG_ERR,"httpd","restore listener %zu: %s",i,
				strerror(restore_error));
			server->listeners[i]=-1;
			restored=false;
			continue;
		}
		if(fd<0){
			aux_log(AUX_LOG_ERR,"httpd","restore listener %zu: %s",i,
				strerror(errno));
			server->listeners[i]=-1;
			restored=false;
			continue;
		}
		server->listeners[i]=fd;
	}
	if(!restored){
		server->listener_degraded=true;
		server->listener_retry_at=monotonic_ms()+HTTPD_LISTENER_RETRY_DELAY_MS;
	}
	errno=error;
}

static int listeners_reopen(httpd_server*server,const httpd_config*config){
	int staged[HTTPD_MAX_LISTENERS],error=0;
	struct sockaddr_storage staged_addresses[HTTPD_MAX_LISTENERS];
	socklen_t staged_lengths[HTTPD_MAX_LISTENERS]={0};
	bool retained[HTTPD_MAX_LISTENERS]={0},retired[HTTPD_MAX_LISTENERS]={0};
	bool opened[HTTPD_MAX_LISTENERS]={0};
	for(size_t i=0;i<HTTPD_MAX_LISTENERS;i++)staged[i]=-1;
	for(size_t i=0;i<config->listener_count;i++){
		const httpd_listen*endpoint=&config->listeners[i];
		size_t old_index=0;
		bool reused=false;
		if(server->config){
			for(size_t j=0;j<server->listener_count;j++){
				if(retained[j]||retired[j]||server->listeners[j]<0||
					!listener_endpoint_has_address(endpoint,&server->listener_addresses[j]))
					continue;
				old_index=j;reused=true;break;
			}
		}
		if(reused){
			staged[i]=server->listeners[old_index];
			staged_addresses[i]=server->listener_addresses[old_index];
			staged_lengths[i]=server->listener_address_lengths[old_index];
			retained[old_index]=true;
			continue;
		}
		/* A changed wildcard/specific endpoint cannot bind until its old
		 * overlapping listener is retired. Restore retired sockets if any
		 * later bind or listen fails.
		 */
		for(size_t j=0;j<server->listener_count;j++){
			if(retained[j]||retired[j]||server->listeners[j]<0||
				!listener_endpoint_overlaps_address(endpoint,&server->listener_addresses[j]))
				continue;
			close(server->listeners[j]);server->listeners[j]=-1;
			retired[j]=true;
		}
		if(!listener_bind(endpoint,&staged[i],&staged_addresses[i],&staged_lengths[i])){
			error=errno?errno:EADDRNOTAVAIL;
			aux_log(AUX_LOG_WARN,"httpd","listen %s:%u: %s",endpoint->address,
				endpoint->port,strerror(error));
			listeners_reopen_rollback(server,staged,opened,retired,error);
			errno=error;return -1;
		}
		HTTPD_SELFTEST_LISTENER_BOUND(i);
		opened[i]=true;
	}
	/*
	 * Every endpoint is bound, so the replacement listeners can start
	 * accepting.  A staged listener never accepts before this point, so a
	 * failed replacement cannot expose a half-open listener.
	 */
	for(size_t i=0;i<config->listener_count;i++){
		const httpd_listen*endpoint=&config->listeners[i];
		bool started;
		if(!opened[i])continue;
		if(HTTPD_SELFTEST_LISTENER_FAIL(i))started=false;
		else started=listener_start(staged[i]);
		if(!started){
			error=errno?errno:EADDRNOTAVAIL;
			aux_log(AUX_LOG_WARN,"httpd","listen %s:%u: %s",endpoint->address,
				endpoint->port,strerror(error));
			listeners_reopen_rollback(server,staged,opened,retired,error);
			errno=error;return -1;
		}
		HTTPD_SELFTEST_LISTENER_STARTED(i);
		aux_log(AUX_LOG_INFO,"httpd","listening on %s:%u",endpoint->address,
			endpoint->port);
	}
	for(size_t i=0;i<server->listener_count;i++)if(!retained[i]&&!retired[i]){
		close(server->listeners[i]);server->listeners[i]=-1;
	}
	for(size_t i=0;i<config->listener_count;i++){
		server->listeners[i]=staged[i];
		server->listener_addresses[i]=staged_addresses[i];
		server->listener_address_lengths[i]=staged_lengths[i];
	}
	server->listener_count=config->listener_count;
	server->listener_degraded=false;
	server->listener_retry_at=0;
	return 0;
}

static void config_event(int bus,int subscription,const ipcbus_message*message,void*opaque){
	httpd_server*server=opaque;
	(void)bus;(void)subscription;
	if(conf_changed(message,HTTPD_CONFIG_PATH)){
		server->dirty=true;
		if(message&&(message->type==IPCBUS_MSG_LOST||message->type==IPCBUS_MSG_HANGUP))
			server->subscription=-1;
	}
}

static bool server_apply_start(httpd_server*server){
	// a unit hands the connection its path is bound to; netd owns the rest of the tree
	server->status_bus=getenv("ESYSMGR_BUS_FD")?ipcbus_import_service():ipcbus_create();
	if(server->status_bus<0)return false;
	server->apply_property=ipcbus_create_property(server->status_bus,HTTPD_BUS_PATH,
		HTTPD_APPLY_RESULT_PROPERTY,IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(server->apply_property<0||ipcbus_chmod(server->apply_property,0444)<0){
		int error=errno;
		if(server->apply_property>=0)close(server->apply_property);
		server->apply_property=-1;
		ipcbus_destroy(server->status_bus);server->status_bus=-1;
		errno=error;return false;
	}
	return true;
}

static void server_apply_stop(httpd_server*server){
	if(server->apply_property>=0)close(server->apply_property);
	if(server->status_bus>=0)ipcbus_destroy(server->status_bus);
	server->apply_property=server->status_bus=-1;
}

static int server_apply_publish(httpd_server*server,bool accepted,int error){
	unsigned char buffer[256];
	ipcbus_writer writer;
	uint64_t generation;
	int result,saved;
	if(server->apply_generation>=(uint64_t)INT64_MAX){errno=EOVERFLOW;return -1;}
	generation=server->apply_generation+1U;
	ipcbus_writer_init(&writer,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,(int64_t)generation);
	ipcbus_write_key(&writer,"accepted");ipcbus_write_bool(&writer,accepted);
	ipcbus_write_key(&writer,"errno");ipcbus_write_int(&writer,error);
	ipcbus_write_key(&writer,"degraded");
	ipcbus_write_bool(&writer,server->listener_degraded);
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;result=-1;}
	else result=ipcbus_property_set_writer(server->apply_property,&writer);
	saved=errno;ipcbus_writer_fini(&writer);
	if(!result)server->apply_generation=generation;
	errno=saved;return result;
}

static bool server_connect(httpd_server*server){
	if(server->bus>=0)return true;
	if((server->bus=ipcbus_create())<0)return false;
	if((server->subscription=conf_watch(server->bus,CONF_NAMESPACE_SYSTEM,
		config_event,server))<0){
		ipcbus_destroy(server->bus);server->bus=-1;return false;
	}
	server->dirty=true;
	return true;
}

static void server_disconnect(httpd_server*server){
	if(server->bus>=0)ipcbus_destroy(server->bus);
	server->bus=-1;server->subscription=-1;
}

static bool listeners_equal(const httpd_config*a,const httpd_config*b){
	if(a->listener_count!=b->listener_count)return false;
	for(size_t i=0;i<a->listener_count;i++){
		if(!listeners_same_endpoint(&a->listeners[i],&b->listeners[i]))return false;
	}
	return true;
}

static bool server_reload(httpd_server*server){
	httpd_config*config=httpd_config_load(server->bus);
	if(!config){
		int error=errno?errno:EINVAL;
		server->dirty=false;
		aux_log(AUX_LOG_WARN,"httpd","configuration load failed: %s",strerror(error));
		if(server_apply_publish(server,false,error)<0)
			aux_log(AUX_LOG_ERR,"httpd","cannot publish configuration result: %s",strerror(errno));
		HTTPD_SELFTEST_APPLIED(false,error);
		errno=error;
		return false;
	}
	httpd_config*old=server->config;
	bool reopen=server->listener_degraded||!old||
		server->listener_count!=config->listener_count||
		!listeners_equal(old,config);
	if(reopen&&listeners_reopen(server,config)<0){
		int error=errno;
		httpd_config_unref(config);
		server->dirty=false;
		aux_log(AUX_LOG_WARN,"httpd","listener replace failed: %s",strerror(error));
		if(server_apply_publish(server,false,error)<0)
			aux_log(AUX_LOG_ERR,"httpd","cannot publish configuration result: %s",strerror(errno));
		HTTPD_SELFTEST_APPLIED(false,error);
		errno=error;
		return false;
	}
	server->config=config;server->dirty=false;
	memset(server->auth_clients,0,
		sizeof(*server->auth_clients)*HTTPD_AUTH_CLIENTS);
	memset(server->auth_budgets,0,
		sizeof(*server->auth_budgets)*HTTPD_AUTH_BUDGETS);
	if(old)httpd_config_unref(old);
	httpd_config_log(config,"configuration loaded");
	if(server_apply_publish(server,true,0)<0){
		int error=errno;
		aux_log(AUX_LOG_ERR,"httpd","cannot publish configuration result: %s",strerror(error));
		HTTPD_SELFTEST_APPLIED(false,error);
		errno=error;return false;
	}
	HTTPD_SELFTEST_APPLIED(true,0);
	errno=0;
	return true;
}

static void connection_remote(int fd,char*client,size_t client_size,char*text,size_t size){
	struct sockaddr_storage address;
	socklen_t length=sizeof(address);
	if(getpeername(fd,(struct sockaddr*)&address,&length)<0){copy_string(text,size,"unknown");return;}
	if(address.ss_family==AF_INET){
		char host[INET_ADDRSTRLEN];
		struct sockaddr_in*in=(struct sockaddr_in*)&address;
		if(inet_ntop(AF_INET,&in->sin_addr,host,sizeof(host))){
			copy_string(client,client_size,host);
			snprintf(text,size,"%s:%u",host,ntohs(in->sin_port));
		}else copy_string(text,size,"unknown");
	}else if(address.ss_family==AF_INET6){
		char host[INET6_ADDRSTRLEN];
		struct sockaddr_in6*in6=(struct sockaddr_in6*)&address;
		if(inet_ntop(AF_INET6,&in6->sin6_addr,host,sizeof(host))){
			copy_string(client,client_size,host);
			snprintf(text,size,"[%s]:%u",host,ntohs(in6->sin6_port));
		}else copy_string(text,size,"unknown");
	}else copy_string(text,size,"unknown");
}

static httpd_connection*server_accept(httpd_server*server,int listener,size_t current){
	if(current>=server->config->max_connections){
		return NULL;
	}
	int fd=accept(listener,NULL,NULL),flags;
	if(fd<0){
		if(errno==EMFILE||errno==ENFILE)
			server->accept_pause_until=monotonic_ms()+1000U;
		return NULL;
	}
	if((flags=fcntl(fd,F_GETFL))<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0||
		fcntl(fd,F_SETFD,FD_CLOEXEC)<0){close(fd);return NULL;}
	int nodelay=1;
	(void)setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&nodelay,sizeof(nodelay));
	httpd_connection*connection=calloc(1,sizeof(*connection));
	if(!connection){close(fd);return NULL;}
	connection->fd=fd;connection->config=server->config;httpd_config_ref(server->config);
	connection->transport_read=plain_read;connection->transport_write=plain_write;
	connection->state=CONN_HEADER;connection->response.body_fd=-1;
	connection->header_deadline=monotonic_ms()+server->config->timeout_ms;
	connection_remote(fd,connection->client,sizeof(connection->client),
		connection->remote,sizeof(connection->remote));
	HTTPD_SELFTEST_ACCEPTED(connection);
	return connection;
}

static size_t address_connections(httpd_connection*const*connections,size_t count,
	const char*address){
	size_t used=0;
	for(size_t i=0;i<count;i++)
		if(!strcmp(connections[i]->client,address))used++;
	return used;
}

static uint64_t connection_deadline(const httpd_connection*connection){
	uint64_t deadline=0;
	switch(connection->state){
	case CONN_HEADER:deadline=connection->keepalive_deadline?:connection->header_deadline;break;
	case CONN_CONTINUE:deadline=connection->write_deadline;break;
	case CONN_BODY_FIXED:case CONN_BODY_CHUNK_SIZE:case CONN_BODY_CHUNK_DATA:
	case CONN_BODY_CHUNK_END:case CONN_BODY_TRAILERS:deadline=connection->body_deadline;break;
	case CONN_WRITE:
		deadline=connection->write_deadline;
		if(connection->write_total_deadline&&
			(!deadline||connection->write_total_deadline<deadline))
			deadline=connection->write_total_deadline;
		break;
	default:break;
	}
	return deadline;
}

static bool connection_expired(const httpd_connection*connection,uint64_t now){
	uint64_t deadline=connection_deadline(connection);
	return deadline&&now>=deadline;
}

static void deadline_min(uint64_t candidate,uint64_t*deadline){
	if(candidate&&(!*deadline||candidate<*deadline))*deadline=candidate;
}

static bool timer_arm(int timer,uint64_t deadline){
	struct itimerspec value={0};
	if(deadline){
		value.it_value.tv_sec=(time_t)(deadline/1000U);
		value.it_value.tv_nsec=(long)(deadline%1000U)*1000000L;
	}
	return timerfd_settime(timer,TFD_TIMER_ABSTIME,&value,NULL)==0;
}

static void timer_drain(int timer){
	uint64_t expirations;
	while(read(timer,&expirations,sizeof(expirations))==sizeof(expirations));
}

static void server_retry(httpd_server*server){
	unsigned delay;
	server_disconnect(server);
	if(server_connect(server)){
		server->reconnect_at=0;server->reconnect_delay=0;return;
	}
	delay=server->reconnect_delay?server->reconnect_delay*2U:1000U;
	if(delay>30000U)delay=30000U;
	server->reconnect_delay=delay;
	server->reconnect_at=monotonic_ms()+delay;
	aux_log(AUX_LOG_WARN,"httpd","configuration service unavailable: %s",strerror(errno));
}

/*
 * A request can arrive while another connection keeps the server busy, so
 * the poll snapshot can be stale when the idle deadline of a connection
 * expires.  Read a request that is already pending once more and answer it
 * instead of dropping a client that asked for something.
 */
static void connection_serve_pending(httpd_connection*connection,httpd_server*server){
	int state=connection->state;
	uint64_t header_deadline=connection->header_deadline;
	uint64_t keepalive_deadline=connection->keepalive_deadline;
	if(connection->eof||state==CONN_CLOSE)return;
	if(state==CONN_HEADER||state==CONN_BODY_FIXED||state==CONN_BODY_CHUNK_SIZE||
		state==CONN_BODY_CHUNK_DATA||state==CONN_BODY_CHUNK_END||
		state==CONN_BODY_TRAILERS){
		if(!connection_read(connection,server)){connection->state=CONN_CLOSE;return;}
		if(connection->state==CONN_HEADER){
			connection->header_deadline=header_deadline;
			connection->keepalive_deadline=keepalive_deadline;
		}
	}
	if(connection->state==CONN_DISPATCH)dispatch_response(connection);
	if((connection->state==CONN_WRITE||connection->state==CONN_CONTINUE)&&
		!connection_write(connection,server,true))connection->state=CONN_CLOSE;
}

static int httpd_loop(httpd_server*server){
	httpd_connection*connections[HTTPD_MAX_CONNECTIONS]={0};
	size_t connection_count=0;
	struct pollfd pollfd[HTTPD_MAX_LISTENERS+HTTPD_MAX_CONNECTIONS+2];
	int timer=timerfd_create(CLOCK_MONOTONIC,TFD_NONBLOCK|TFD_CLOEXEC);
	if(timer<0){aux_log(AUX_LOG_ERR,"httpd","timerfd_create: %s",strerror(errno));return -1;}
	while(!httpd_stop){
		if(server->subscription<0){
			uint64_t now=monotonic_ms();
			if(server->bus>=0)server_disconnect(server);
			if(!server->reconnect_at||now>=server->reconnect_at)server_retry(server);
		}
		if(server->listener_degraded&&server->bus>=0&&server->listener_retry_at&&
			monotonic_ms()>=server->listener_retry_at){
			server->listener_retry_at=0;
			server->dirty=true;
		}
		if(server->dirty&&server->bus>=0){
			server_reload(server);
			if(server->listener_degraded&&!server->listener_retry_at)
				server->listener_retry_at=monotonic_ms()+1000U;
		}
		size_t polled=0;
		uint64_t loop_now=monotonic_ms();
		if(server->accept_pause_until&&loop_now>=server->accept_pause_until)
			server->accept_pause_until=0;
		unsigned accepted=0;
		for(size_t i=0;i<server->listener_count&&
			accepted<HTTPD_ACCEPT_BURST&&
			connection_count<server->config->max_connections&&
			(!server->accept_pause_until||loop_now>=server->accept_pause_until);i++){
			pollfd[polled]=(struct pollfd){.fd=server->listeners[i],.events=POLLIN};
			polled++;
		}
		size_t listener_polled=polled;
		size_t connection_polled=connection_count;
		for(size_t i=0;i<connection_count;i++){
			short events=POLLIN;
			if(connections[i]->state==CONN_WRITE||connections[i]->state==CONN_CONTINUE)events=POLLOUT;
			pollfd[polled]=(struct pollfd){.fd=connections[i]->fd,.events=events};
			polled++;
		}
		int bus_polled=-1,timer_polled,bus_timeout=-1;
		if(server->bus>=0){
			bus_polled=(int)polled;
			pollfd[polled++]=(struct pollfd){.fd=server->bus,.events=POLLIN};
			bus_timeout=ipcbus_timeout(server->bus);
		}
		timer_polled=(int)polled;
		pollfd[polled++]=(struct pollfd){.fd=timer,.events=POLLIN};
		uint64_t deadline=0,now=monotonic_ms();
		if(server->bus>=0&&bus_timeout>=0)deadline_min(now+(uint64_t)bus_timeout,&deadline);
		deadline_min(server->reconnect_at,&deadline);
		deadline_min(server->listener_retry_at,&deadline);
		deadline_min(server->accept_pause_until,&deadline);
		for(size_t i=0;i<connection_count;i++)deadline_min(connection_deadline(connections[i]),&deadline);
		if(!timer_arm(timer,deadline)){
			aux_log(AUX_LOG_ERR,"httpd","timerfd_settime: %s",strerror(errno));break;
		}
		int ready=poll(pollfd,polled,-1);
		if(ready<0&&errno!=EINTR){
			aux_log(AUX_LOG_ERR,"httpd","poll: %s",strerror(errno));break;
		}
		if(ready<0)continue;
		if(pollfd[timer_polled].revents&POLLIN)timer_drain(timer);
		if(bus_polled>=0&&pollfd[bus_polled].revents&(POLLERR|POLLHUP|POLLNVAL)){
			server->subscription=-1;
		}else if(server->bus>=0&&(pollfd[bus_polled].revents&POLLIN||
			(bus_timeout==0&&pollfd[timer_polled].revents))){
			if(ipcbus_poll(server->bus,0)<0&&errno!=EINTR&&errno!=EAGAIN)server->subscription=-1;
		}
		for(size_t i=0;i<connection_polled;i++){
			httpd_connection*connection=connections[i];
			short revents=pollfd[listener_polled+i].revents;
			if(connection->fd<0)continue;
			if(revents&(POLLERR|POLLNVAL)){connection->state=CONN_CLOSE;continue;}
			if(revents&POLLIN&&connection->state!=CONN_WRITE&&connection->state!=CONN_CLOSE){
				if(!connection_read(connection,server)){connection->state=CONN_CLOSE;}
			}
			if(connection->state==CONN_DISPATCH)dispatch_response(connection);
			if((connection->state==CONN_WRITE||connection->state==CONN_CONTINUE)&&
				(revents&POLLOUT||connection->output_length)){
				if(!connection_write(connection,server,true))connection->state=CONN_CLOSE;
			}
			if(revents&POLLHUP&&connection->state!=CONN_WRITE)connection->state=CONN_CLOSE;
			if(connection_expired(connection,monotonic_ms())){
				/*
				 * Another connection may have kept the server busy
				 * while this client waited, so the poll snapshot can
				 * be stale.  Serve a request that is already pending
				 * instead of dropping a client that asked for
				 * something.
				 */
				connection_serve_pending(connection,server);
				if(connection_expired(connection,monotonic_ms()))
					connection->state=CONN_CLOSE;
			}
		}
		/* Existing ready clients get a turn before the listener backlog. */
		for(size_t i=0;i<listener_polled;i++){
			if(!(pollfd[i].revents&POLLIN))continue;
			for(;;){
				if(accepted>=HTTPD_ACCEPT_BURST)break;
				httpd_connection*connection=server_accept(server,server->listeners[i],connection_count);
				if(!connection)break;
				accepted++;
				if(connection_count>=HTTPD_MAX_CONNECTIONS){
					connection_close(connection);break;
				}
				if(address_connections(connections,connection_count,connection->client)>=
					server->config->max_address_connections){
					connection_close(connection);
					continue;
				}
				connections[connection_count++]=connection;
			}
		}
		size_t kept=0;
		for(size_t i=0;i<connection_count;i++){
			if(connections[i]->state==CONN_CLOSE){connection_close(connections[i]);continue;}
			connections[kept++]=connections[i];
		}
		connection_count=kept;
	}
	for(size_t i=0;i<connection_count;i++)connection_close(connections[i]);
	server_listeners_close(server);
	close(timer);
	return 0;
}

static void httpd_help(void){
	puts("Usage: nettools httpd [OPTION...]\n\n"
	     "Serve HTTP/1.1 static files and script routes from confd\n"
	     "configuration at /network/httpd.  The service is not started by default.\n\n"
	     "  -h, --help    show this help");
}

static void startup_report(bool accepted,int error){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char failure[32];
	const char*message="OK\n";
	size_t length=3,used=0;
	int fd;
	if(!text||(fd=atoi(text))<3)return;
	if(!accepted){
		int count=snprintf(failure,sizeof(failure),"ERR %d\n",error?error:EIO);
		if(count>0&&(size_t)count<sizeof(failure))message=failure,length=(size_t)count;
	}
	while(used<length){
		ssize_t written=write(fd,message+used,length-used);
		if(written>0){used+=(size_t)written;continue;}
		if(written<0&&errno==EINTR)continue;
		break;
	}
	close(fd);
}

int httpd_main(int argc,char**argv){
	struct sigaction action={.sa_handler=stop_signal};
	httpd_server server={.bus=-1,.subscription=-1,.status_bus=-1,
		.apply_property=-1,.running=true};
	int result=1,error;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")){httpd_help();return 0;}
		fprintf(stderr,"httpd: unknown argument: %s\n",argv[i]);return 2;
	}
	sigemptyset(&action.sa_mask);
	sigaction(SIGINT,&action,NULL);sigaction(SIGTERM,&action,NULL);
	signal(SIGPIPE,SIG_IGN);
	if(!(server.auth_clients=calloc(HTTPD_AUTH_CLIENTS,sizeof(*server.auth_clients)))){
		error=errno;startup_report(false,error);return 1;
	}
	if(!(server.auth_budgets=calloc(HTTPD_AUTH_BUDGETS,sizeof(*server.auth_budgets)))){
		error=errno;free(server.auth_clients);startup_report(false,error);return 1;
	}
	for(size_t i=0;i<HTTPD_MAX_LISTENERS;i++)server.listeners[i]=-1;
	if(!server_apply_start(&server)){
		error=errno;startup_report(false,error);goto done;
	}
	if(!server_connect(&server)){
		error=errno?errno:EIO;
		if(server_apply_publish(&server,false,error)<0)
			aux_log(AUX_LOG_ERR,"httpd","cannot publish configuration result: %s",strerror(errno));
		startup_report(false,error);goto done;
	}else if(!server_reload(&server)){
		error=errno?errno:EIO;
		HTTPD_SELFTEST_STARTUP_RESULT(false,error);
		startup_report(false,error);goto done;
	}
	startup_report(true,0);
	result=httpd_loop(&server);
	done:
	if(server.config)httpd_config_unref(server.config);
	server_disconnect(&server);
	server_apply_stop(&server);
	free(server.auth_clients);
	free(server.auth_budgets);
	return result;
}
