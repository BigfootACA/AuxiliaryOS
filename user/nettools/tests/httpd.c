/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifdef CONFIG_FUSE_FS
#define FUSE_USE_VERSION 31
#endif
#include<tests/wait.h>
#include"../httpd.h"
#include"../httpd-script-private.h"
#include<arpa/inet.h>
#include<aux-log.h>
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#ifdef CONFIG_FUSE_FS
#include<fuse3/fuse.h>
#endif
#include<net/if.h>
#include<netdb.h>
#include<poll.h>
#include<pty.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/ioctl.h>
#include<sys/mount.h>
#include<sys/time.h>
#include<sys/un.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#define HTTPD_TEST_ROOT "/tmp/httpd"
#define HTTPD_SLOW_ROOT "/tmp/httpd-slow"
#define HTTPD_SLOW_SIZE 20000U
#define HTTPD_SLOW_READ 100U
#define HTTPD_TEST_IPV4 "127.0.0.1"
#define HTTPD_TEST_IPV6 "::1"
#define HTTPD_TEST_PORT "18080"
#define HTTPD_TEST_PORT6 "18081"
#define HTTPD_TEST_BAD_PORT "18082"
#define HTTPD_TEST_PROBE_PORT "18083"
#define HTTPD_TEST_NOFILE 40U
#define HTTPD_TEST_INHERITED_FD 511
#define HTTPD_TEST_SECRET_DIR "/tmp/httpd-secret"
#define HTTPD_TEST_SECRET HTTPD_TEST_SECRET_DIR "/store"
#define HTTPD_TEST_SECRET_CACHE HTTPD_TEST_SECRET_DIR "/cache"
#define HTTPD_TEST_SECRET_EMPTY HTTPD_TEST_SECRET_DIR "/empty"
#define HTTPD_TEST_TIMEOUT_CLOSE_MS 5000
#define HTTPD_TEST_LOG_QUERY "httpd-private-query-value"
#define HTTPD_TEST_INHERITED_MARKER "HTTPD_INLINE_SECRET_7E93A2D1"
#define HTTPD_TEST_PASS_HASH \
	"$6$rounds=1000$codexsalt$" \
	"jpRyetL9Q7QdVupeVBOBRNCzA4rsNoT1B0OoUJSTBiIOWSSiYdUyn" \
	"jhlK78rPpvApNENF81EoyDDEJyU/B9CI0"
#define HTTPD_TEST_ROTATED_HASH \
	"$6$rounds=1000$codexsalt$" \
	"z2TdgJNLnmCNMdqVBFoMd6HIvKoNX9rUjHGCn57WDLkXlc75utCl" \
	"pLSc.TPiSIBGWbYK2UntoLzhsykX8e86K1"
#ifdef CONFIG_SCRIPT_MICROPYTHON
#define HTTPD_TEST_TOKEN_ENGINE "py"
#define HTTPD_TEST_TOKEN_FILE HTTPD_TEST_ROOT "/token.py"
#define HTTPD_TEST_TOKEN_BODY "py-engine"
#else
#define HTTPD_TEST_TOKEN_ENGINE "js"
#define HTTPD_TEST_TOKEN_FILE HTTPD_TEST_ROOT "/js.js"
#define HTTPD_TEST_TOKEN_BODY "js:/token"
#endif

typedef struct test_response{
	char head[8192];
	unsigned char*body;
	size_t length;
	int status;
	bool chunked;
}test_response;

typedef struct test_reader{
	int fd;
	uint64_t deadline;
	unsigned char data[4096];
	size_t offset,length;
}test_reader;

typedef struct reload_event{
	uint64_t generation;
	unsigned phase,index;
	bool accepted;
	int error;
}reload_event;

enum{
	HTTPD_TEST_APPLY_RESULT,
	HTTPD_TEST_LISTENER_BOUND,
	HTTPD_TEST_LISTENER_STARTED,
	HTTPD_TEST_LISTENER_RESTORE_FAILED,
	HTTPD_TEST_STARTUP_RESULT,
	HTTPD_TEST_CONNECTION_ACCEPTED,
	HTTPD_TEST_REQUEST_DISPATCH,
	HTTPD_TEST_RESPONSE_SERVED,
	HTTPD_TEST_BODY_WAIT,
};

static unsigned passed,failed,skipped,log_records;
static bool confd_up,logd_up,secret_up;
static bool log_probe_seen,log_query_leak;
static test_response response_a,response_b;
static test_reader exchange_reader;
static int config_ack=-1,config_notify=-1,config_control=-1;
static uint64_t config_generation,apply_generation;
static bool reload_accepted;
static bool reload_degraded;
static uint64_t reload_generation;
static int reload_error;
static unsigned reload_listener_binds,reload_listener_starts;
static bool httpd_running;

extern int httpd_main(int argc,char**argv);
extern bool httpd_test_write_deadline_retry(void);
extern bool httpd_test_take_restore_result_barrier(void);

void httpd_test_applied(uint64_t config_generation,bool accepted,int error){
	struct reload_event event={.generation=config_generation,
		.phase=HTTPD_TEST_APPLY_RESULT,.accepted=accepted,.error=error};
	if(!accepted&&httpd_test_take_restore_result_barrier()){
		unsigned char release;
		event.phase=HTTPD_TEST_LISTENER_RESTORE_FAILED;
		if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
		if(config_control>=0&&read(config_control,&release,sizeof(release))<0&&
			errno==EINTR)return;
		return;
	}
	if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
}

void httpd_test_accepted(int fd,const char*address){
	const char*last=strrchr(address,'.');
	int send_buffer=4096;
	struct reload_event event={.generation=reload_generation,
		.phase=HTTPD_TEST_CONNECTION_ACCEPTED,
		.index=last?(unsigned)strtoul(last+1,NULL,10):0};
	(void)setsockopt(fd,SOL_SOCKET,SO_SNDBUF,&send_buffer,sizeof(send_buffer));
	if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
}

void httpd_test_dispatch(const char*path){
	struct reload_event event={.generation=reload_generation,
		.phase=HTTPD_TEST_REQUEST_DISPATCH};
	if(strcmp(path,"/slowcap"))return;
	if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
}

void httpd_test_served(const char*path){
	struct reload_event event={.generation=reload_generation,
		.phase=HTTPD_TEST_RESPONSE_SERVED};
	if(strcmp(path,"/slowburst"))return;
	if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
}

void httpd_test_body_wait(const char*path){
	struct reload_event event={.generation=reload_generation,
		.phase=HTTPD_TEST_BODY_WAIT};
	if(strcmp(path,"/basic"))return;
	if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
}

void httpd_test_listener_started(uint64_t generation,unsigned index,bool barrier){
	struct reload_event event={.generation=generation,
		.phase=HTTPD_TEST_LISTENER_STARTED,.index=index};
	unsigned char release;
	if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
	if(barrier&&config_control>=0){
		if(read(config_control,&release,sizeof(release))<0&&errno==EINTR)return;
	}
}

void httpd_test_listener_bound(uint64_t generation,unsigned index){
	struct reload_event event={.generation=generation,
		.phase=HTTPD_TEST_LISTENER_BOUND,.index=index};
	if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
}

void httpd_test_startup_result(bool accepted,int error){
	struct reload_event event={.phase=HTTPD_TEST_STARTUP_RESULT,
		.accepted=accepted,.error=error};
	unsigned char release;
	if(config_notify>=0)(void)write(config_notify,&event,sizeof(event));
	if(!accepted&&config_control>=0&&
		read(config_control,&release,sizeof(release))<0&&errno==EINTR)return;
}

bool httpd_test_listener_fail(uint64_t generation,unsigned index,unsigned fail_at){
	(void)generation;
	if(!fail_at||index+1U!=fail_at)return false;
	errno=EADDRINUSE;
	return true;
}

typedef struct apply_result{
	uint64_t generation;
	bool accepted,degraded;
	int error;
}apply_result;

static bool read_apply_result(int bus,apply_result*status){
	ipcbus_result result={0};
	int64_t generation,error;
	bool accepted,degraded,valid=false;
	if(ipcbus_read_property(bus,HTTPD_BUS_PATH,HTTPD_APPLY_RESULT_PROPERTY,&result)<0){
		printf("httpd selftest: ApplyResult read failed: %s\n",strerror(errno));
		return false;
	}
	bool is_map=ipcbus_view_type(result.value)==IPCBUS_TYPE_MAP;
	bool have_degraded=is_map&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"degraded"),&degraded);
	if(!have_degraded)degraded=false;
	if(is_map&&
		ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&generation)&&
		generation>0&&ipcbus_view_bool(ipcbus_view_get(result.value,"accepted"),&accepted)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"errno"),&error)&&
		error>=0&&error<=INT_MAX){
		*status=(apply_result){.generation=(uint64_t)generation,
			.accepted=accepted,.degraded=degraded,.error=(int)error};
		valid=true;
	}
	if(!valid)printf("httpd selftest: ApplyResult has invalid map type %u\n",
		(unsigned)ipcbus_view_type(result.value));
	ipcbus_result_release(bus,&result);
	return valid;
}

static void drain_reload_events(void){
	if(config_ack<0)return;
	for(;;){
		struct reload_event event;
		ssize_t length=read(config_ack,&event,sizeof(event));
		if(length<0&&errno==EINTR)continue;
		if(length!=(ssize_t)sizeof(event))break;
		if(event.phase==HTTPD_TEST_LISTENER_BOUND)reload_listener_binds++;
		if(event.phase==HTTPD_TEST_LISTENER_STARTED)reload_listener_starts++;
	}
}

static void drain_server_events(void){
	if(config_ack<0)return;
	struct reload_event event;
	while(read(config_ack,&event,sizeof(event))==(ssize_t)sizeof(event));
}

static uint64_t now_ms(void);

static bool burst_order_is_fair(unsigned timeout_ms){
	uint64_t deadline=now_ms()+timeout_ms;
	for(;;){
		struct pollfd ready={.fd=config_ack,.events=POLLIN};
		struct reload_event event;
		uint64_t now=now_ms();
		if(now>=deadline)return false;
		int result=poll(&ready,1,(int)(deadline-now));
		if(result<0&&errno==EINTR)continue;
		if(result<=0)return false;
		ssize_t length=read(config_ack,&event,sizeof(event));
		if(length<0&&(errno==EINTR||errno==EAGAIN))continue;
		if(length!=(ssize_t)sizeof(event))return false;
		if(event.phase==HTTPD_TEST_CONNECTION_ACCEPTED&&event.index==3)return false;
		if(event.phase==HTTPD_TEST_RESPONSE_SERVED)return true;
	}
}

static bool config_property_advanced(int bus,uint64_t previous){
	uint64_t deadline=now_ms()+15000U;
	reload_listener_binds=reload_listener_starts=0;
	for(;;){
		apply_result status={0};
		bool readable=read_apply_result(bus,&status);
		if(readable&&status.generation>previous){
			reload_generation=status.generation;
			reload_accepted=status.accepted;
			reload_degraded=status.degraded;
			reload_error=status.error;
			apply_generation=status.generation;
			drain_reload_events();
			return true;
		}
		if(now_ms()>=deadline){
			printf("httpd selftest: ApplyResult wait previous %llu readable %d generation %llu accepted %d degraded %d errno %d\n",
				(unsigned long long)previous,readable,
				(unsigned long long)status.generation,status.accepted,
				status.degraded,status.error);
			fflush(stdout);
			errno=ETIMEDOUT;return false;
		}
		usleep(10000);
	}
}

static bool config_applied(int bus,uint64_t wanted){
	uint64_t deadline=now_ms()+15000U;
	for(;;){
		struct pollfd ready={.fd=config_ack,.events=POLLIN};
		struct reload_event event;
		uint64_t now=now_ms();
		if(now>=deadline){
			printf("httpd selftest: apply wait timed out wanted %llu ack %d current %llu\n",
				(unsigned long long)wanted,config_ack,(unsigned long long)apply_generation);
			errno=ETIMEDOUT;return false;
		}
		int result=poll(&ready,1,(int)(deadline-now));
		if(result<0&&errno==EINTR)continue;
		if(result<=0){
			printf("httpd selftest: apply wait poll result %d wanted %llu ack %d\n",
				result,(unsigned long long)wanted,config_ack);
			errno=ETIMEDOUT;return false;
		}
		ssize_t length=read(config_ack,&event,sizeof(event));
		if(length<0&&(errno==EINTR||errno==EAGAIN))continue;
		if(length!=(ssize_t)sizeof(event))return false;
		if(event.phase==HTTPD_TEST_LISTENER_BOUND&&event.generation==wanted){
			reload_listener_binds++;
			continue;
		}
		if(event.phase==HTTPD_TEST_LISTENER_STARTED&&event.generation==wanted){
			reload_listener_starts++;
			continue;
		}
		if(event.phase!=HTTPD_TEST_APPLY_RESULT||event.generation!=wanted){
			printf("httpd selftest: skip apply event phase %u generation %llu wanted %llu\n",
				event.phase,(unsigned long long)event.generation,
				(unsigned long long)wanted);
			continue;
		}
		apply_result status;
		if(!read_apply_result(bus,&status)){
			printf("httpd selftest: apply event generation %llu could not read ApplyResult: %s\n",
				(unsigned long long)event.generation,strerror(errno));
			return false;
		}
		if(status.generation<=apply_generation){
			printf("httpd selftest: apply event generation %llu result %llu not newer than %llu accepted %d errno %d\n",
				(unsigned long long)event.generation,(unsigned long long)status.generation,
				(unsigned long long)apply_generation,status.accepted,status.error);
			return false;
		}
		reload_generation=status.generation;
		reload_accepted=status.accepted;
		reload_degraded=status.degraded;
		reload_error=status.error;
		apply_generation=status.generation;
		if(reload_accepted!=event.accepted||reload_error!=event.error){
			printf("httpd selftest: apply event mismatch generation %llu accepted %d errno %d result accepted %d errno %d\n",
				(unsigned long long)event.generation,event.accepted,event.error,
				reload_accepted,reload_error);
			return false;
		}
		drain_reload_events();
		return true;
	}
}

static void check(bool ok,const char*name){
	printf("httpd selftest: %s: %s\n",ok?"ok":"FAIL",name);
	if(ok)passed++;else failed++;
}

static void skip(const char*name){
	printf("httpd selftest: SKIP: %s\n",name);
	skipped++;
}

static uint64_t now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static bool wait_listener_started(uint64_t wanted,unsigned index){
	bool bound=false;
	uint64_t deadline=now_ms()+10000U;
	for(;;){
		struct reload_event event;
		struct pollfd ready={.fd=config_ack,.events=POLLIN};
		uint64_t now=now_ms();
		if(now>=deadline)return false;
		int timeout=(int)(deadline-now);
		int result=poll(&ready,1,timeout);
		if(result<0&&errno==EINTR)continue;
		if(result<=0)return false;
		ssize_t length=read(config_ack,&event,sizeof(event));
		if(length!=(ssize_t)sizeof(event))return false;
		if(event.generation!=wanted)continue;
		if(event.phase==HTTPD_TEST_LISTENER_BOUND)bound=true;
		if(event.phase==HTTPD_TEST_LISTENER_STARTED)
			return bound&&event.index==index;
	}
}

static bool peer_closed_without_response(int fd,unsigned timeout_ms){
	uint64_t deadline=now_ms()+timeout_ms;
	for(;;){
		struct pollfd ready={.fd=fd,.events=POLLIN|POLLHUP|POLLERR};
		uint64_t now=now_ms();
		if(now>=deadline)return false;
		int timeout=(int)(deadline-now);
		int result=poll(&ready,1,timeout);
		if(result<0&&errno==EINTR)continue;
		if(result<=0){
			if(!result)printf("httpd selftest: rolled-back peer stayed open after %u ms\n",timeout_ms);
			return false;
		}
		char data[1024];
		ssize_t length=recv(fd,data,sizeof(data),MSG_DONTWAIT);
		if(length>0){
			printf("httpd selftest: rolled-back peer received %zd response bytes\n",length);
			return false;
		}
		if(!length){
			printf("httpd selftest: rolled-back peer received EOF instead of ECONNRESET\n");
			return false;
		}
		if(errno==ECONNRESET)return true;
		if(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK)continue;
		printf("httpd selftest: rolled-back peer recv failed: %s\n",strerror(errno));
		return false;
	}
}

static bool write_file(const char*path,const char*text){
	FILE*file=fopen(path,"w");
	if(!file)return false;
	bool ok=fputs(text,file)>=0;
	return fclose(file)==0&&ok;
}

static bool write_fixture(const char*path,const char*text){
	if(write_file(path,text))return true;
	printf("httpd selftest: fixture %s: %s\n",path,strerror(errno));
	return false;
}

static bool make_directory(const char*path){
	return mkdir(path,0755)==0||errno==EEXIST;
}

static bool make_socket_file(const char*path){
	/* Named pipes are unsupported; a socket node is also non-regular. */
	if(strlen(path)>=UNIX_PATH_MAX){
		errno=ENAMETOOLONG;
		return false;
	}
	int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
	if(fd<0)return false;
	struct sockaddr_un address={.sun_family=AF_UNIX};
	memcpy(address.sun_path,path,strlen(path)+1);
	bool ok=bind(fd,(struct sockaddr*)&address,
		(socklen_t)(sizeof(address.sun_family)+strlen(path)+1))==0;
	int error=errno;
	close(fd);
	errno=error;
	return ok;
}

static bool map_set(ipcbus_value*map,const char*key,ipcbus_value*value){
	if(!value)return false;
	return ipcbus_value_set(map,key,value)==0;
}

static bool map_string(ipcbus_value*map,const char*key,const char*value){
	return map_set(map,key,ipcbus_value_string(value));
}

static bool map_integer(ipcbus_value*map,const char*key,int64_t value){
	return map_set(map,key,ipcbus_value_int(value));
}

static bool map_bool(ipcbus_value*map,const char*key,bool value){
	return map_set(map,key,ipcbus_value_bool(value));
}

static ipcbus_value*methods(const char*first,const char*second){
	ipcbus_value*array=ipcbus_value_array();
	if(!array||ipcbus_value_append(array,ipcbus_value_string(first))<0)return NULL;
	if(second&&ipcbus_value_append(array,ipcbus_value_string(second))<0)return NULL;
	return array;
}

static ipcbus_value*static_route_root(const char*path,const char*root,const char*index,
	const char*auth){
	ipcbus_value*route=ipcbus_value_map(),*headers=ipcbus_value_map();
	if(!route||!headers||!map_string(route,"path",path)||
		!map_bool(route,"prefix",true)||!map_string(route,"handler","static")||
		!map_string(route,"root",root)||!map_string(route,"index",index)||
		(auth&&!map_string(route,"auth",auth))||
		!map_set(route,"methods",methods("GET","HEAD"))||
		!map_string(headers,"X-Httpd-Test","route")||
		!map_set(route,"headers",headers)||!map_string(route,"cors","*"))return NULL;
	return route;
}

static ipcbus_value*static_route_auth(const char*path,const char*auth){
	return static_route_root(path,HTTPD_TEST_ROOT "/www","index.html",auth);
}

static ipcbus_value*static_route_at(const char*path){
	return static_route_auth(path,"none");
}

static ipcbus_value*static_route(void){
	return static_route_at("/static");
}

static ipcbus_value*inherit_route(const char*path){
	return static_route_auth(path,NULL);
}

static ipcbus_value*script_route(const char*path,const char*engine,const char*file){
	ipcbus_value*route=ipcbus_value_map();
	if(!route||!map_string(route,"path",path)||!map_string(route,"handler","script")||
		!map_string(route,"engine",engine)||!map_string(route,"file",file)||
		!map_string(route,"auth","none")||
		!map_set(route,"methods",methods("GET",NULL))||
		!map_integer(route,"timeout_ms",3000)||
		!map_integer(route,"memory_bytes",64U*1024U*1024U)||
		!map_integer(route,"max_response",1048576))return NULL;
	return route;
}

static ipcbus_value*config_value(bool extra){
	ipcbus_value*routes=ipcbus_value_map(),*root=ipcbus_value_map();
	ipcbus_value*listen=ipcbus_value_array(),*value,*auth,*permissions,*headers;
	if(!routes||!root||!listen)return NULL;
	if(ipcbus_value_append(listen,ipcbus_value_string(HTTPD_TEST_IPV4 ":" HTTPD_TEST_PORT))<0||
		ipcbus_value_append(listen,ipcbus_value_string("[" HTTPD_TEST_IPV6 "]:" HTTPD_TEST_PORT6))<0)
		return NULL;
	if(!map_set(routes,"static",static_route())||
		!map_set(routes,"public",static_route_at("/public"))||
		!map_set(routes,"slowfile",static_route_root("/slowfile",HTTPD_SLOW_ROOT,"","none")))
		return NULL;
	if(!(value=script_route("/custom-js","js",HTTPD_TEST_ROOT "/js.js"))||
		!map_bool(value,"chunked",true)||!map_string(value,"cors","*")||
		!map_set(routes,"custom-js",value))return NULL;
	headers=ipcbus_value_map();
	if(!headers||!map_string(headers,"Cache-Control","no-store")||
		!map_set(value,"headers",headers))return NULL;
	if(!(value=script_route("/basic","lua",HTTPD_TEST_ROOT "/basic.lua"))||
		!map_set(value,"methods",methods("POST",NULL))||!map_string(value,"cors","*"))return NULL;
	auth=ipcbus_value_map();
	if(!auth||!map_string(auth,"type","basic")||!map_string(auth,"user","guest")||
		!map_string(auth,"password","guest")||!map_set(value,"auth",auth)||
		!map_set(routes,"basic",value))return NULL;
	if(!(value=script_route("/token",HTTPD_TEST_TOKEN_ENGINE,HTTPD_TEST_TOKEN_FILE)))return NULL;
	auth=ipcbus_value_map();
	if(!auth||!map_string(auth,"type","token")||!map_string(auth,"token","sekret")||
		!map_set(value,"auth",auth)||!map_set(routes,"token",value))return NULL;
	if(!(value=script_route("/slow","js",HTTPD_TEST_ROOT "/slow.js"))||
		!map_integer(value,"timeout_ms",100)||!map_set(routes,"slow",value))return NULL;
	if(!(value=script_route("/slowcap","js",HTTPD_TEST_ROOT "/slow.js"))||
		!map_integer(value,"timeout_ms",60000)||!map_set(routes,"slowcap",value))return NULL;
	if(!(value=script_route("/slowburst","js",HTTPD_TEST_ROOT "/slow.js"))||
		!map_integer(value,"timeout_ms",HTTPD_MAX_SCRIPT_TIMEOUT)||
		!map_set(routes,"slowburst",value))return NULL;
	if(!(value=script_route("/memory","js",HTTPD_TEST_ROOT "/memory.js"))||
		!map_integer(value,"memory_bytes",16U*1024U*1024U)||
		!map_set(routes,"memory",value))return NULL;
	if(!(value=script_route("/deny","js",HTTPD_TEST_ROOT "/deny.js"))||
		!map_set(routes,"deny",value))return NULL;
	if(!(value=script_route("/allow","js",HTTPD_TEST_ROOT "/allow.js"))||
		!map_integer(value,"uid",HTTPD_DEFAULT_SCRIPT_UID))return NULL;
	permissions=ipcbus_value_array();
	if(!permissions||ipcbus_value_append(permissions,ipcbus_value_string("/network"))<0||
		!map_set(value,"permissions",permissions)||!map_set(routes,"allow",value))return NULL;
	if(!(value=script_route("/large","js",HTTPD_TEST_ROOT "/large.js"))||
		!map_integer(value,"max_response",1024)||!map_set(routes,"large",value))return NULL;
	if(!(value=script_route("/no-content","js",HTTPD_TEST_ROOT "/no-content.js"))||
		!map_set(routes,"no-content",value))return NULL;
	if(!(value=script_route("/not-modified","js",HTTPD_TEST_ROOT "/not-modified.js"))||
		!map_set(routes,"not-modified",value))return NULL;
	if(!(value=script_route("/","js",HTTPD_TEST_ROOT "/js.js"))||
		!map_set(routes,"root",value))return NULL;
	if(!(value=script_route("/c","c",HTTPD_TEST_ROOT "/handler.c"))||
		!map_bool(value,"trusted",true)||!map_integer(value,"memory_bytes",134217728)||
		!map_set(routes,"c",value))return NULL;
	if(!(value=script_route("/c-denied","c",HTTPD_TEST_ROOT "/handler.c"))||
		!map_set(routes,"c-denied",value))return NULL;
	if(!(value=script_route("/uid","c",HTTPD_TEST_ROOT "/uid.c"))||
		!map_bool(value,"trusted",true)||!map_set(routes,"uid",value))return NULL;
	if(!(value=script_route("/fds","c",HTTPD_TEST_ROOT "/fds.c"))||
		!map_bool(value,"trusted",true)||!map_set(routes,"fds",value))return NULL;
	if(!(value=script_route("/isolate","c",HTTPD_TEST_ROOT "/isolate.c"))||
		!map_bool(value,"trusted",true)||!map_integer(value,"uid",HTTPD_DEFAULT_SCRIPT_UID)||
		!map_integer(value,"memory_bytes",128U*1024U*1024U)||
		!map_set(routes,"isolate",value))return NULL;
	if(extra){
		if(!(value=script_route("/live","js",HTTPD_TEST_ROOT "/js.js"))||
			!map_set(routes,"live",value))return NULL;
	}
	if(!map_set(root,"listen",listen)||!map_string(root,"mime",GUI_MIME_DATABASE_PATH)||
		!map_integer(root,"max_connections",16)||
		!map_integer(root,"max_connections_per_address",8)||
		!map_integer(root,"max_body_bytes",1024)||
		!map_integer(root,"header_bytes",1024)||
		!map_integer(root,"header_count",16)||
		!map_integer(root,"metadata_bytes",256)||
		!map_integer(root,"chunk_count",8)||
		!map_integer(root,"trailer_count",4)||
		!map_integer(root,"request_timeout_ms",1000)||
		!map_integer(root,"keepalive_timeout_ms",1000)||
		!map_integer(root,"write_timeout_ms",1000)||
		!map_set(root,"routes",routes))return NULL;
	return root;
}

static bool config_publish_async(int bus,ipcbus_value*root){
	if(!root)return false;
	if(!map_integer(root,"selftest_generation",(int64_t)++config_generation)){
		ipcbus_value_free(root);return false;
	}
	int result=conf_set_tree(bus,CONF_NAMESPACE_SYSTEM,HTTPD_CONFIG_PATH,root);
	int error=errno;
	if(result<0)ipcbus_value_free(root);
	errno=error;
	return result==0;
}

static bool config_publish(int bus,ipcbus_value*root){
	if(!config_publish_async(bus,root))return false;
	return !httpd_running||config_applied(bus,config_generation);
}

static bool config_with_extra(int bus,bool extra){
	return config_publish(bus,config_value(extra));
}

static bool config_io_observe(int bus,bool enabled){
	ipcbus_value*root=config_value(false);
	if(!root)return false;
	if(!map_bool(root,"selftest_io_observe",enabled)){
		ipcbus_value_free(root);return false;
	}
	return config_publish(bus,root);
}

static int busy_listener(void){
	struct sockaddr_in address={.sin_family=AF_INET,.sin_port=htons(18082)};
	int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
	if(fd<0)return -1;
	if(inet_pton(AF_INET,HTTPD_TEST_IPV4,&address.sin_addr)!=1||
		bind(fd,(struct sockaddr*)&address,sizeof(address))<0||listen(fd,1)<0){
		int error=errno;
		close(fd);errno=error;return -1;
	}
	return fd;
}

static ipcbus_value*config_with_busy_listener(void){
	ipcbus_value*root=config_value(false),*listen;
	if(!root)return NULL;
	if(!(listen=ipcbus_value_array())||
		ipcbus_value_append(listen,ipcbus_value_string(HTTPD_TEST_IPV4 ":" HTTPD_TEST_PORT))<0||
		ipcbus_value_append(listen,ipcbus_value_string(HTTPD_TEST_IPV4 ":" HTTPD_TEST_PROBE_PORT))<0||
		ipcbus_value_append(listen,ipcbus_value_string(HTTPD_TEST_IPV4 ":" HTTPD_TEST_BAD_PORT))<0||
		!map_set(root,"listen",listen)){
		ipcbus_value_free(root);return NULL;
	}
	return root;
}

static ipcbus_value*config_with_listeners(const char*first,const char*second,
	bool observe,unsigned fail_at,unsigned fail_restore_at){
	ipcbus_value*root=config_value(false),*listen=ipcbus_value_array();
	if(!root||!listen||ipcbus_value_append(listen,ipcbus_value_string(first))<0||
		(second&&ipcbus_value_append(listen,ipcbus_value_string(second))<0)){
		ipcbus_value_free(root);
		ipcbus_value_free(listen);
		return NULL;
	}
	if(!map_set(root,"listen",listen)){
		ipcbus_value_free(root);
		return NULL;
	}
	if(!map_bool(root,"selftest_listen_observe",observe)||
		!map_integer(root,"selftest_fail_listen",fail_at)||
		!map_integer(root,"selftest_fail_restore",fail_restore_at)){
		ipcbus_value_free(root);
		return NULL;
	}
	return root;
}

static ipcbus_value*config_with_listener_route(const char*endpoint){
	ipcbus_value*root=config_value(true),*listen=ipcbus_value_array();
	if(!root||!listen||ipcbus_value_append(listen,ipcbus_value_string(endpoint))<0){
		ipcbus_value_free(root);
		ipcbus_value_free(listen);
		return NULL;
	}
	if(!map_set(root,"listen",listen)){
		ipcbus_value_free(root);return NULL;
	}
	return root;
}

static bool config_auth(int bus,int mode){
	ipcbus_value*root=ipcbus_value_map(),*routes=ipcbus_value_map();
	ipcbus_value*listen=ipcbus_value_array(),*auth;
	const char*path=mode==3?"/secretcfg":mode?"/badcfg":NULL;
	if(!root||!routes||!listen||
		ipcbus_value_append(listen,ipcbus_value_string(HTTPD_TEST_IPV4 ":" HTTPD_TEST_PORT))<0||
		!map_set(routes,"inherit",inherit_route("/inherit"))||
		!map_set(routes,"target",static_route_at(path?path:"/public"))||
		!map_set(root,"listen",listen)||!map_string(root,"mime",GUI_MIME_DATABASE_PATH)||
		!map_set(root,"routes",routes))goto fail;
	if(mode==1){
		if(!map_bool(root,"auth",false))goto fail;
		return config_publish(bus,root);
	}
	auth=ipcbus_value_map();
	if(!auth)goto fail;
	if(mode==0){
		if(!map_string(auth,"type","basic")||!map_string(auth,"user","guest")||
			!map_string(auth,"password","guest"))goto fail;
	}else if(mode==2){
		if(!map_string(auth,"type","basic")||!map_string(auth,"user","guest"))goto fail;
	}else{
		if(!map_string(auth,"type","token")||
			!map_string(auth,"secret","/run/secrets/http-token"))goto fail;
	}
	if(!map_set(root,"auth",auth))goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);
	return false;
}

static bool config_root_string(int bus){
	ipcbus_value*root=ipcbus_value_map(),*listen=ipcbus_value_array(),*auth;
	if(!root||!listen||ipcbus_value_append(listen,
		ipcbus_value_string(HTTPD_TEST_IPV4 ":" HTTPD_TEST_PORT))<0)goto fail;
	auth=ipcbus_value_map();
	if(!auth||!map_string(auth,"type","basic")||!map_string(auth,"user","guest")||
		!map_string(auth,"password","guest")||!map_set(root,"auth",auth)||
		!map_set(root,"listen",listen)||!map_string(root,"mime",GUI_MIME_DATABASE_PATH)||
		!map_string(root,"root",HTTPD_TEST_ROOT "/www"))goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);
	return false;
}

static bool config_basic_secret_keepalive(int bus,const char*secret,
	uint64_t keepalive){
	ipcbus_value*root=config_value(false),*routes,*route,*auth;
	if(!root)return false;
	routes=ipcbus_value_get(root,"routes");
	route=ipcbus_value_get(routes,"basic");
	auth=ipcbus_value_map();
	if(!routes||!route||!auth||!map_string(auth,"type","basic")||
		!map_string(auth,"user","u")||!map_string(auth,"secret",secret)||
		!map_set(route,"auth",auth)||
		!map_integer(root,"keepalive_timeout_ms",(int64_t)keepalive))goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);
	return false;
}

static bool config_basic_secret_path(int bus,const char*secret){
	return config_basic_secret_keepalive(bus,secret,1000);
}

static bool config_basic_secret(int bus){
	return config_basic_secret_path(bus,HTTPD_TEST_SECRET);
}

static bool config_basic_secret_slots(int bus,const char*slot_secret){
	ipcbus_value*root=config_value(false),*routes,*route,*auth;
	if(!root)return false;
	routes=ipcbus_value_get(root,"routes");
	route=ipcbus_value_get(routes,"basic");
	auth=ipcbus_value_map();
	if(!routes||!route||!auth||!map_string(auth,"type","basic")||
		!map_string(auth,"user","u")||!map_string(auth,"secret",HTTPD_TEST_SECRET)||
		!map_set(route,"auth",auth))goto fail;
	auth=ipcbus_value_map();
	if(!(route=script_route("/slot","lua",HTTPD_TEST_ROOT "/basic.lua"))||!auth||
		!map_set(route,"methods",methods("POST",NULL))||
		!map_string(auth,"type","basic")||!map_string(auth,"user","u")||
		!map_string(auth,"secret",slot_secret)||!map_set(route,"auth",auth)||
		!map_set(routes,"slot",route))goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);
	return false;
}

static bool config_token_secret_path(int bus,const char*secret){
	ipcbus_value*root=config_value(false),*routes,*route,*auth;
	if(!root)return false;
	routes=ipcbus_value_get(root,"routes");
	route=script_route("/empty-secret",HTTPD_TEST_TOKEN_ENGINE,HTTPD_TEST_TOKEN_FILE);
	auth=ipcbus_value_map();
	if(!routes||!route||!auth||!map_string(auth,"type","token")||
		!map_string(auth,"secret",secret)||!map_set(route,"auth",auth)||
		!map_set(routes,"empty-secret",route))goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);
	return false;
}

static bool config_basic_padding(int bus){
	ipcbus_value*root=config_value(false),*routes,*route,*auth;
	if(!root)return false;
	routes=ipcbus_value_get(root,"routes");
	route=ipcbus_value_get(routes,"basic");
	auth=ipcbus_value_map();
	if(!routes||!route||!auth||!map_string(auth,"type","basic")||
		!map_string(auth,"user","us")||!map_string(auth,"password","p")||
		!map_set(route,"auth",auth))goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);
	return false;
}

static bool config_connection_limits(int bus){
	ipcbus_value*root=config_value(false);
	if(!root)return false;
	if(!map_integer(root,"max_connections_per_address",1)||
		!map_integer(root,"max_requests_per_connection",1)){
		ipcbus_value_free(root);return false;
	}
	return config_publish(bus,root);
}

static bool config_write_timeout(int bus,uint64_t per_write,uint64_t total){
	ipcbus_value*root=config_value(false);
	if(!root)return false;
	if(!map_integer(root,"write_timeout_ms",(int64_t)per_write)||
		!map_integer(root,"write_total_timeout_ms",(int64_t)total)){
		ipcbus_value_free(root);return false;
	}
	return config_publish(bus,root);
}

static bool config_blocked_script(int bus,const char*file){
	ipcbus_value*root=config_value(false),*routes,*route;
	if(!root)return false;
	routes=ipcbus_value_get(root,"routes");
	route=script_route("/fifo","js",file);
	if(!routes||!route||!map_integer(route,"timeout_ms",200)||
		!map_integer(root,"max_request_bytes",512*1024)||
		!map_integer(root,"max_body_bytes",512*1024)||
		!map_set(routes,"fifo",route))goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);return false;
}

static bool config_timeout_close(int bus){
	ipcbus_value*root=config_value(false),*routes,*route,*permissions;
	if(!root)return false;
	routes=ipcbus_value_get(root,"routes");
	route=script_route("/timeout-close","c",HTTPD_TEST_ROOT "/timeout-close.c");
	permissions=ipcbus_value_array();
	if(!routes||!route||!map_bool(route,"trusted",true)||
		!map_integer(route,"timeout_ms",HTTPD_TEST_TIMEOUT_CLOSE_MS)||
		!permissions||
		ipcbus_value_append(permissions,ipcbus_value_string("/network"))<0||
		ipcbus_value_append(permissions,ipcbus_value_string("/system/log"))<0||
		!map_set(route,"permissions",permissions)||
		!map_set(routes,"timeout-close",route))goto fail;
	route=script_route("/timeout-early","c",HTTPD_TEST_ROOT "/timeout-early.c");
	permissions=ipcbus_value_array();
	if(!route||!permissions||!map_bool(route,"trusted",true)||
		!map_integer(route,"timeout_ms",HTTPD_TEST_TIMEOUT_CLOSE_MS)||
		ipcbus_value_append(permissions,ipcbus_value_string("/system/log"))<0||
		!map_set(route,"permissions",permissions)||
		!map_set(routes,"timeout-early",route))goto fail;
	route=script_route("/timeout-large","c",HTTPD_TEST_ROOT "/timeout-large.c");
	permissions=ipcbus_value_array();
	if(!route||!permissions||!map_bool(route,"trusted",true)||
		!map_integer(route,"timeout_ms",HTTPD_TEST_TIMEOUT_CLOSE_MS)||
		!map_integer(route,"max_response",1)||
		ipcbus_value_append(permissions,ipcbus_value_string("/network"))<0||
		ipcbus_value_append(permissions,ipcbus_value_string("/system/log"))<0||
		!map_set(route,"permissions",permissions)||
		!map_set(routes,"timeout-large",route))goto fail;
	return config_publish(bus,root)&&reload_accepted&&!reload_error;
fail:
	ipcbus_value_free(root);return false;
}

static bool config_missing_auth(int bus){
	ipcbus_value*root=ipcbus_value_map(),*listen=ipcbus_value_array();
	ipcbus_value*routes=ipcbus_value_map(),*route=ipcbus_value_map(),*headers=ipcbus_value_map();
	if(!root||!listen||!routes||!route||!headers||
		ipcbus_value_append(listen,ipcbus_value_string(HTTPD_TEST_IPV4 ":" HTTPD_TEST_PORT))<0||
		!map_string(route,"path","/badpublic")||!map_bool(route,"prefix",true)||
		!map_string(route,"handler","static")||!map_string(route,"root",HTTPD_TEST_ROOT "/www")||
		!map_string(route,"index","index.html")||!map_set(route,"methods",methods("GET","HEAD"))||
		!map_set(route,"headers",headers)||!map_set(routes,"badpublic",route)||
		!map_set(root,"listen",listen)||!map_string(root,"mime",GUI_MIME_DATABASE_PATH)||
		!map_set(root,"routes",routes))goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);
	return false;
}

static bool config_default_listener(int bus){
	ipcbus_value*root=ipcbus_value_map(),*routes=ipcbus_value_map(),*route;
	if(!root||!routes)goto fail;
	if(!(route=script_route("/uid","c",HTTPD_TEST_ROOT "/uid.c"))||
		!map_bool(route,"trusted",true)||!map_set(routes,"uid",route))goto fail;
	if(!(route=script_route("/fds","c",HTTPD_TEST_ROOT "/fds.c"))||
		!map_bool(route,"trusted",true)||!map_set(routes,"fds",route))goto fail;
	if(!(route=script_route("/isolate","c",HTTPD_TEST_ROOT "/isolate.c"))||
		!map_bool(route,"trusted",true)||!map_integer(route,"uid",HTTPD_DEFAULT_SCRIPT_UID)||
		!map_integer(route,"memory_bytes",128U*1024U*1024U)||
		!map_set(routes,"isolate",route))goto fail;
	if(!map_string(root,"mime",GUI_MIME_DATABASE_PATH)||!map_set(root,"routes",routes))
		goto fail;
	return config_publish(bus,root);
fail:
	ipcbus_value_free(root);return false;
}

static bool config_rejects_privileged_route(int bus){
	static const struct {const char*field;int64_t identity;} identities[]={
		{"uid",0},{"uid",1},{"uid",65535},{"uid",99999},{"uid",200000},
		{"gid",0},{"gid",1},{"gid",65535},{"gid",99999},{"gid",200000},
	};
	bool ok=true;
	for(size_t i=0;i<sizeof(identities)/sizeof(*identities);i++){
		ipcbus_value*root=config_value(false),*routes,*route;
		httpd_config*loaded;
		if(!root||(routes=ipcbus_value_get(root,"routes"))==NULL||
			!(route=script_route("/invalid-identity","js",HTTPD_TEST_ROOT "/js.js"))||
			!map_integer(route,identities[i].field,identities[i].identity)||
			!map_set(routes,"invalid-identity",route)||!config_publish(bus,root)){
			ok=false;
			continue;
		}
		errno=0;
		loaded=httpd_config_load(bus);
		ok=ok&&!loaded&&errno==EACCES;
		if(loaded)httpd_config_unref(loaded);
	}
	return ok&&config_with_extra(bus,false);
}

static bool make_test_secret(int bus){
	if(!make_directory(HTTPD_TEST_SECRET_DIR)||chmod(HTTPD_TEST_SECRET_DIR,0700)<0){
		printf("httpd selftest: private secret directory: %s\n",strerror(errno));
		return false;
	}
	if(conf_secret_open(bus,HTTPD_TEST_SECRET ".db",HTTPD_TEST_SECRET ".key",true)<0){
		int error=errno,status=0;
		conf_secret_status(bus,&status);
		printf("httpd selftest: open secret store: %s (status %d, uid %u)\n",
			strerror(error),status,(unsigned)getuid());
		return false;
	}
	if(conf_secret_set(bus,HTTPD_TEST_SECRET,CONF_SECRET_PASSWORD,"pass",4)<0){
		printf("httpd selftest: set secret: %s\n",strerror(errno));
		return false;
	}
	return true;
}

static int reader_fill(test_reader*reader){
	if(reader->offset<reader->length)return 1;
	for(;;){
		struct pollfd event={.fd=reader->fd,.events=POLLIN};
		int timeout=-1;
		if(reader->deadline){
			uint64_t now=now_ms();
			if(now>=reader->deadline){errno=ETIMEDOUT;return -1;}
			timeout=(int)(reader->deadline-now);
		}
		int ready=test_wait_poll(&event,1,timeout);
		if(ready<0&&errno==EINTR)continue;
		if(ready<=0){errno=ready<0?errno:ETIMEDOUT;return -1;}
		ssize_t got=recv(reader->fd,reader->data,sizeof(reader->data),MSG_DONTWAIT);
		if(got>0){reader->offset=0;reader->length=(size_t)got;return 1;}
		if(!got){errno=EPIPE;return -1;}
		if(errno==EAGAIN||errno==EWOULDBLOCK)continue;
		if(errno==EINTR)continue;
		return -1;
	}
}

static int reader_getc(test_reader*reader){
	if(reader_fill(reader)<0)return -1;
	return reader->data[reader->offset++];
}

static int reader_line(test_reader*reader,char*line,size_t size){
	size_t used=0;
	for(;;){
		int c=reader_getc(reader);
		if(c<0)return -1;
		if(c=='\n')break;
		if(used+1>=size){errno=EMSGSIZE;return -1;}
		line[used++]=(char)c;
	}
	if(used&&line[used-1]=='\r')used--;
	line[used]=0;
	return 0;
}

static int reader_exact(test_reader*reader,void*data,size_t size){
	unsigned char*out=data;
	while(size){
		if(reader_fill(reader)<0)return -1;
		size_t take=reader->length-reader->offset;
		if(take>size)take=size;
		memcpy(out,reader->data+reader->offset,take);
		reader->offset+=take;out+=take;size-=take;
	}
	return 0;
}

static bool reader_closed(test_reader*reader){
	for(;;){
		if(reader->offset<reader->length)return false;
		struct pollfd event={.fd=reader->fd,.events=POLLIN|POLLHUP};
		int ready=test_wait_poll(&event,1,-1);
		if(ready<0&&errno==EINTR)continue;
		if(ready<=0)return false;
		ssize_t got=recv(reader->fd,reader->data,sizeof(reader->data),MSG_DONTWAIT);
		if(!got)return true;
		if(got>0)return false;
		if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)continue;
		return errno==ECONNRESET||errno==ENOTCONN;
	}
}

static const char*response_header(const test_response*response,const char*name){
	const char*line=strstr(response->head,"\r\n");
	if(!line)return NULL;
	line+=2;
	while(*line){
		const char*end=strstr(line,"\r\n");
		const char*colon=memchr(line,':',end?(size_t)(end-line):strlen(line));
		if(colon&&(size_t)(colon-line)==strlen(name)&&
			!strncasecmp(line,name,strlen(name))){
			const char*value=colon+1;
			while(*value==' '||*value=='\t')value++;
			return value;
		}
		if(!end)break;
		line=end+2;
	}
	return NULL;
}

static bool header_equals(const test_response*response,const char*name,const char*value){
	const char*text=response_header(response,name);
	if(!text)return false;
	size_t length=strlen(value);
	return !strncasecmp(text,value,length)&&(text[length]=='\r'||text[length]==0);
}

static int body_append(test_response*response,const void*data,size_t size){
	unsigned char*next=realloc(response->body,response->length+size+1);
	if(!next)return -1;
	response->body=next;
	if(size)memcpy(next+response->length,data,size);
	response->length+=size;next[response->length]=0;
	return 0;
}

static void response_clear(test_response*response){
	free(response->body);
	memset(response,0,sizeof(*response));
}

static void dump_response(const char*name,const test_response*response){
	printf("httpd selftest: %s: status %d chunked %d length %zu\n",name,
		response->status,response->chunked,response->length);
	printf("httpd selftest: %s headers:\n%s",name,response->head);
	if(response->body)printf("httpd selftest: %s body: %s\n",name,(const char*)response->body);
}

static int read_response(test_reader*reader,bool head,test_response*response){
	char line[512],*at;
	size_t left;
	response_clear(response);
	at=response->head;left=sizeof(response->head);
	if(reader_line(reader,line,sizeof(line))<0)return -1;
	if(sscanf(line,"HTTP/%*s %d",&response->status)!=1)return -1;
	int length=snprintf(at,left,"%s\r\n",line);
	if(length<0||(size_t)length>=left){errno=EMSGSIZE;return -1;}
	at+=length;left-=(size_t)length;
	for(;;){
		if(reader_line(reader,line,sizeof(line))<0)return -1;
		length=snprintf(at,left,"%s\r\n",line);
		if(length<0||(size_t)length>=left){errno=EMSGSIZE;return -1;}
		at+=length;left-=(size_t)length;
		if(!line[0])break;
	}
	const char*encoding=response_header(response,"Transfer-Encoding");
	response->chunked=encoding&&!strncasecmp(encoding,"chunked",7);
	if(!head&&response->status!=204&&response->status!=304&&response->chunked){
		for(;;){
			if(reader_line(reader,line,sizeof(line))<0)return -1;
			char*end=NULL;
			errno=0;
			unsigned long long size=strtoull(line,&end,16);
			if(errno||end==line||(*end&&*end!=';')){errno=EINVAL;return -1;}
			if(!size){
				do{if(reader_line(reader,line,sizeof(line))<0)return -1;}while(line[0]);
				break;
			}
			unsigned char*chunk=malloc((size_t)size);
			if(!chunk)return -1;
			int result=reader_exact(reader,chunk,(size_t)size);
			if(!result)result=body_append(response,chunk,(size_t)size);
			free(chunk);
			if(result<0)return -1;
			if(reader_exact(reader,line,2)<0||line[0]!='\r'||line[1]!='\n'){
				errno=EPROTO;return -1;
			}
		}
	}else if(!head&&response->status!=204&&response->status!=304){
		const char*value=response_header(response,"Content-Length");
		size_t size=value?strtoull(value,NULL,10):0;
		if(value&&size){
			unsigned char*body=malloc(size+1);
			if(!body)return -1;
			if(reader_exact(reader,body,size)<0){free(body);return -1;}
			body[size]=0;response->body=body;response->length=size;
		}
	}
	return 0;
}

static int connect_endpoint_from(const char*host,const char*port,const char*source){
	struct addrinfo hints={.ai_family=AF_UNSPEC,.ai_socktype=SOCK_STREAM,
		.ai_flags=AI_NUMERICHOST|AI_NUMERICSERV};
	struct addrinfo*result=NULL,*address;
	int error=getaddrinfo(host,port,&hints,&result);
	if(error){errno=EINVAL;return -1;}
	int fd=-1;
	for(address=result;address;address=address->ai_next){
		fd=socket(address->ai_family,address->ai_socktype|SOCK_CLOEXEC,address->ai_protocol);
		if(fd<0)continue;
		if(source){
			struct sockaddr_in local={.sin_family=AF_INET};
			if(address->ai_family!=AF_INET||inet_pton(AF_INET,source,&local.sin_addr)!=1||
				bind(fd,(struct sockaddr*)&local,sizeof(local))<0){close(fd);fd=-1;continue;}
		}
		if(connect(fd,address->ai_addr,address->ai_addrlen)==0)break;
		close(fd);fd=-1;
	}
	freeaddrinfo(result);
	return fd;
}

static bool local_alias(const char*address,bool add){
	struct aux_ifaddrreq request={0};
	struct sockaddr_in value={.sin_family=AF_INET};
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	bool ok=false;
	if(fd<0||inet_pton(AF_INET,address,&value.sin_addr)!=1)goto done;
	snprintf(request.ifar_name,sizeof(request.ifar_name),"lo");
	memcpy(&request.ifar_addr,&value,sizeof(value));
	if(add){
		inet_pton(AF_INET,"255.0.0.0",&value.sin_addr);
		memcpy(&request.ifar_netmask,&value,sizeof(value));
		inet_pton(AF_INET,"127.255.255.255",&value.sin_addr);
		memcpy(&request.ifar_broadaddr,&value,sizeof(value));
		inet_pton(AF_INET,address,&value.sin_addr);
		memcpy(&request.ifar_addr,&value,sizeof(value));
	}
	ok=ioctl(fd,add?AUX_SIOCAIFADDR:AUX_SIOCDIFADDR,&request)==0;
done:
	if(fd>=0)close(fd);
	return ok;
}

static int connect_endpoint(const char*host,const char*port){
	return connect_endpoint_from(host,port,NULL);
}

static bool send_all(int fd,const void*data,size_t size){
	const unsigned char*at=data;
	while(size){
		ssize_t sent=send(fd,at,size,0);
		if(sent>0){at+=sent;size-=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		return false;
	}
	return true;
}

static int exchange(int fd,const char*request,bool head,test_response*response){
	if(!send_all(fd,request,strlen(request)))return -1;
	exchange_reader=(test_reader){.fd=fd};
	return read_response(&exchange_reader,head,response);
}

/* Read a response that must arrive, without hanging on a dropped peer. */
static bool response_wait(int fd,test_response*response,unsigned timeout_ms){
	exchange_reader=(test_reader){.fd=fd,.deadline=now_ms()+timeout_ms};
	return read_response(&exchange_reader,false,response)==0;
}

static int request_endpoint(const char*host,const char*port,
	const char*request,bool head,test_response*response){
	int fd=connect_endpoint(host,port);
	if(fd<0)return -1;
	int result=exchange(fd,request,head,response);
	close(fd);
	return result;
}

static int request_endpoint_from(const char*host,const char*port,const char*source,
	const char*request,bool head,test_response*response){
	int fd=connect_endpoint_from(host,port,source);
	if(fd<0)return -1;
	int result=exchange(fd,request,head,response);
	close(fd);
	return result;
}

static int raw_request_endpoint(const void*request,size_t length,bool head,
	test_response*response){
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	if(fd<0)return -1;
	int result=send_all(fd,request,length)?0:-1;
	exchange_reader=(test_reader){.fd=fd};
	if(!result)result=read_response(&exchange_reader,head,response);
	close(fd);
	return result;
}

static bool wait_status(const char*request,int status,unsigned timeout_ms){
	(void)timeout_ms;
	int previous=-1;
	{
		test_wait _do_wait=test_wait_begin("loop exit when !result&&response_a.status==status",__FILE__,__LINE__);
		do{
			int result=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,request,false,&response_a);
			if(!result&&response_a.status==status)return true;
			int current=result<0?-errno:response_a.status;
			if(current!=previous){
				printf("httpd selftest: awaiting status %d, received %d\n",status,current);
				previous=current;
			}
			usleep(50000);
		}while(((true) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
}

static bool wait_listener(const char*host,const char*port,bool up,unsigned timeout_ms){
	(void)timeout_ms;
	{
		test_wait _do_wait=test_wait_begin("loop exit when up OR !up",__FILE__,__LINE__);
		do{
			int fd=connect_endpoint(host,port);
			if(fd>=0){close(fd);if(up)return true;}else
			if(!up)return true;
			usleep(50000);
		}while(((true) && (test_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
}

static bool wait_listener_bounded(const char*host,const char*port,bool up,
	unsigned timeout_ms){
	uint64_t deadline=now_ms()+timeout_ms;
	for(;;){
		int fd=connect_endpoint(host,port);
		if(fd>=0){
			close(fd);
			if(up)return true;
		}else if(!up)return true;
		uint64_t now=now_ms();
		if(now>=deadline)return false;
		usleep(10000);
	}
}

static void on_confd_ready(int bus,int subscription,const ipcbus_message*message,void*data){
	(void)bus;(void)subscription;(void)data;
	if(message->type==IPCBUS_MSG_UP)confd_up=true;
}

static void on_logd_ready(int bus,int subscription,const ipcbus_message*message,void*data){
	(void)bus;(void)subscription;(void)data;
	if(message->type==IPCBUS_MSG_UP)logd_up=true;
}

static pid_t spawn_program_limit(char*const argv[],rlim_t nofile,int inherited_fd){
	fflush(stdout);
	pid_t child=fork();
	if(!child){
		struct rlimit limit;
		unsetenv("ESYSMGR_STARTUP_FD");
		if(inherited_fd){
			int fd=open("/dev/null",O_RDONLY);
			if(fd<0||dup2(fd,inherited_fd)<0)_exit(126);
			if(fd!=inherited_fd)close(fd);
		}
		if(nofile){
			if(getrlimit(RLIMIT_NOFILE,&limit)<0)_exit(126);
			limit.rlim_cur=nofile;
			if(setrlimit(RLIMIT_NOFILE,&limit)<0)_exit(126);
		}
		execv(argv[0],argv);
		_exit(127);
	}
	return child;
}

static pid_t spawn_program(char*const argv[]){
	return spawn_program_limit(argv,0,0);
}

static pid_t spawn_httpd(int*startup_fd){
	int acknowledgement[2],control[2],ready[2]={-1,-1};
	if(pipe2(acknowledgement,O_CLOEXEC)<0)return -1;
	if(pipe2(control,O_CLOEXEC)<0){close(acknowledgement[0]);close(acknowledgement[1]);return -1;}
	if(startup_fd&&pipe2(ready,O_CLOEXEC)<0){
		close(acknowledgement[0]);close(acknowledgement[1]);
		close(control[0]);close(control[1]);return -1;
	}
	fflush(stdout);
	pid_t child=fork();
	if(!child){
		struct rlimit limit;
		close(acknowledgement[0]);
		close(control[1]);
		if(startup_fd)close(ready[0]);
		config_notify=acknowledgement[1];
		config_control=control[0];
		if(startup_fd){
			char descriptor[24];
			snprintf(descriptor,sizeof(descriptor),"%d",ready[1]);
			if(fcntl(ready[1],F_SETFD,0)<0||setenv("ESYSMGR_STARTUP_FD",descriptor,1)<0)_exit(126);
		}else unsetenv("ESYSMGR_STARTUP_FD");
		int fd=open("/dev/null",O_RDONLY);
		if(fd<0||dup2(fd,HTTPD_TEST_INHERITED_FD)<0)_exit(126);
		if(fd!=HTTPD_TEST_INHERITED_FD)close(fd);
		if(getrlimit(RLIMIT_NOFILE,&limit)<0)_exit(126);
		limit.rlim_cur=HTTPD_TEST_NOFILE;
		if(setrlimit(RLIMIT_NOFILE,&limit)<0)_exit(126);
		char notify_descriptor[24],control_descriptor[24];
		snprintf(notify_descriptor,sizeof(notify_descriptor),"%d",config_notify);
		snprintf(control_descriptor,sizeof(control_descriptor),"%d",config_control);
		if(fcntl(config_notify,F_SETFD,0)<0||fcntl(config_control,F_SETFD,0)<0)_exit(126);
		char*argv[]={"/bin/httpd-selftest","--server",notify_descriptor,
			control_descriptor,NULL};
		execv(argv[0],argv);
		_exit(127);
	}
	close(acknowledgement[1]);
	close(control[0]);
	if(startup_fd)close(ready[1]);
	if(child<0){
		close(acknowledgement[0]);close(control[1]);
		if(startup_fd)close(ready[0]);
		return -1;
	}
	config_ack=acknowledgement[0];
	(void)fcntl(config_ack,F_SETFL,O_NONBLOCK);
	config_control=control[1];
	if(startup_fd)*startup_fd=ready[0];
	return child;
}

static bool startup_read_line(int fd,char*line,size_t size,unsigned timeout_ms){
	size_t used=0;
	uint64_t deadline=now_ms()+timeout_ms;
	if(fd<0||!line||size<2)return false;
	while(used+1U<size){
		struct pollfd ready={.fd=fd,.events=POLLIN|POLLHUP};
		uint64_t now=now_ms();
		if(now>=deadline)return false;
		int result=poll(&ready,1,(int)(deadline-now));
		if(result<0&&errno==EINTR)continue;
		if(result<=0)return false;
		ssize_t length=read(fd,line+used,size-used-1U);
		if(length<0&&errno==EINTR)continue;
		if(length<=0)return false;
		used+=(size_t)length;line[used]=0;
		if(memchr(line,'\n',used))return true;
	}
	return false;
}

static bool wait_startup_failure_event(void){
	uint64_t deadline=now_ms()+10000U;
	for(;;){
		struct pollfd ready={.fd=config_ack,.events=POLLIN};
		struct reload_event event;
		uint64_t now=now_ms();
		if(now>=deadline)return false;
		int result=poll(&ready,1,(int)(deadline-now));
		if(result<0&&errno==EINTR)continue;
		if(result<=0)return false;
		ssize_t length=read(config_ack,&event,sizeof(event));
		if(length!=(ssize_t)sizeof(event))return false;
		if(event.phase==HTTPD_TEST_STARTUP_RESULT)return !event.accepted&&event.error==EINVAL;
	}
}

static bool wait_httpd_event(unsigned phase,unsigned index,unsigned timeout_ms){
	uint64_t deadline=now_ms()+timeout_ms;
	for(;;){
		struct pollfd ready={.fd=config_ack,.events=POLLIN};
		struct reload_event event;
		uint64_t now=now_ms();
		if(now>=deadline)return false;
		int result=poll(&ready,1,(int)(deadline-now));
		if(result<0&&errno==EINTR)continue;
		if(result<=0)return false;
		ssize_t length=read(config_ack,&event,sizeof(event));
		if(length<0&&errno==EAGAIN)continue;
		if(length<0&&errno==EINTR)continue;
		if(length!=(ssize_t)sizeof(event))return false;
		if(event.phase==phase&&(!index||event.index==index))return true;
	}
}

static bool test_startup_failure(int bus){
	ipcbus_value*invalid=config_with_listeners("invalid",NULL,false,0,0);
	int ready=-1,status=0;
	pid_t child;
	char line[32]={0};
	apply_result result;
	struct pollfd pending;
	unsigned char release=1;
	if(!invalid||conf_set_tree(bus,CONF_NAMESPACE_SYSTEM,HTTPD_CONFIG_PATH,invalid)<0){
		ipcbus_value_free(invalid);return false;
	}
	child=spawn_httpd(&ready);
	if(child<=0||ready<0)return false;
	bool reported=wait_startup_failure_event();
	bool observable=reported&&read_apply_result(bus,&result)&&result.generation==1U&&
		!result.accepted&&result.error==EINVAL;
	pending=(struct pollfd){.fd=ready,.events=POLLIN|POLLHUP};
	bool not_ready=poll(&pending,1,0)==0;
	if(config_control>=0)(void)write(config_control,&release,sizeof(release));
	bool startup_error=startup_read_line(ready,line,sizeof(line),3000U)&&
		!strcmp(line,"ERR 22\n");
	close(ready);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	bool exited=WIFEXITED(status)&&WEXITSTATUS(status)!=0;
	if(config_ack>=0)close(config_ack);
	if(config_control>=0)close(config_control);
	config_ack=config_control=-1;
	check(observable,"startup failure is visible through the HTTPD apply property");
	check(not_ready&&startup_error&&exited,
		"startup reports errno and does not signal ready after the initial apply fails");
	return observable&&not_ready&&startup_error&&exited;
}

static bool test_fresh_request_while_busy(int bus){
	static const char slow_request[]=
		"GET /slowcap HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	static const char fresh_request[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	static const char body_head[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Content-Length: 1\r\nConnection: close\r\n\r\n";
	bool alias=local_alias("127.0.0.2",true);
	bool configured=config_io_observe(bus,true);
	drain_server_events();
	int slow=alias&&configured?connect_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,"127.0.0.2"):-1;
	int fresh=alias&&configured?connect_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,"127.0.0.2"):-1;
	int body=alias&&configured?connect_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,"127.0.0.2"):-1;
	bool body_header=body>=0&&send_all(body,body_head,sizeof(body_head)-1U);
	bool slow_accepted=slow>=0&&wait_httpd_event(HTTPD_TEST_CONNECTION_ACCEPTED,2,5000U);
	bool fresh_accepted=slow_accepted&&wait_httpd_event(HTTPD_TEST_CONNECTION_ACCEPTED,2,5000U);
	bool body_accepted=fresh_accepted&&wait_httpd_event(HTTPD_TEST_CONNECTION_ACCEPTED,2,5000U);
	bool body_waiting=body_header&&body_accepted&&wait_httpd_event(HTTPD_TEST_BODY_WAIT,0,5000U);
	bool slow_sent=body_waiting&&send_all(slow,slow_request,sizeof(slow_request)-1U);
	bool slow_running=slow_sent&&wait_httpd_event(HTTPD_TEST_REQUEST_DISPATCH,0,5000U);
	bool fresh_sent=slow_running&&fresh>=0&&send_all(fresh,fresh_request,sizeof(fresh_request)-1U);
	bool body_sent=slow_running&&body>=0&&send_all(body,"x",1);
	bool fresh_answered=fresh_sent&&response_wait(fresh,&response_b,8000U)&&response_b.status==200;
	bool body_answered=body_sent&&response_wait(body,&response_a,8000U)&&response_a.status==200&&
		response_a.body&&response_a.length==1&&response_a.body[0]=='x';
	bool disabled=config_io_observe(bus,false);
	if(!fresh_answered||!body_answered)
		printf("httpd selftest: fresh busy configured %d accepted %d/%d/%d body %d slow %d sent %d/%d response %d/%d errno %s\n",
			configured,slow_accepted,fresh_accepted,body_accepted,body_waiting,slow_running,
			fresh_sent,body_sent,fresh_answered,body_answered,strerror(errno));
	if(slow>=0)close(slow);
	if(fresh>=0)close(fresh);
	if(body>=0)close(body);
	local_alias("127.0.0.2",false);
	return configured&&slow_running&&fresh_answered&&body_answered&&disabled;
}

static bool run_quiet(char*const argv[]){
	fflush(stdout);
	pid_t child=fork();
	if(!child){
		unsetenv("ESYSMGR_STARTUP_FD");
		int fd=open("/dev/null",O_WRONLY|O_CLOEXEC);
		if(fd>=0){dup2(fd,STDOUT_FILENO);dup2(fd,STDERR_FILENO);close(fd);}
		execv(argv[0],argv);
		_exit(127);
	}
	int status=0;
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool copy_file(const char*source,const char*target){
	char buffer[2048];
	int input=open(source,O_RDONLY|O_CLOEXEC),output=-1;
	bool ok=false;
	if(input<0)return false;
	unlink(target);
	if((output=open(target,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0700))<0)goto done;
	for(;;){
		ssize_t got=read(input,buffer,sizeof(buffer));
		if(!got){ok=true;break;}
		if(got<0){
			if(errno==EINTR)continue;
			break;
		}
		const char*at=buffer;
		ssize_t left=got;
		while(left>0){
			ssize_t written=write(output,at,(size_t)left);
			if(written>0){at+=written;left-=written;continue;}
			if(written<0&&errno==EINTR)continue;
			goto done;
		}
	}
done:
	if(input>=0)close(input);
	if(output>=0&&close(output)<0)ok=false;
	if(!ok)unlink(target);
	return ok;
}

static void test_secure_worker(void){
	static const char path[]="/tmp/httpd-suid-nettools";
	if(geteuid()){
		skip("a setuid HTTP script worker refuses its private mode");
		return;
	}
	if(!copy_file("/bin/nettools",path)||chmod(path,04755)<0){
		printf("httpd selftest: prepare setuid worker: %s\n",strerror(errno));
		check(false,"a setuid HTTP script worker refuses its private mode");
		unlink(path);return;
	}
	pid_t child=fork();
	if(!child){
		int fd=open("/dev/null",O_RDONLY|O_CLOEXEC);
		if(fd<0||dup2(fd,3)<0)_exit(127);
		if(fd!=3)close(fd);
		if(setgid(65534)<0||setuid(65534)<0)_exit(127);
		char*const arguments[]={"nettools","--httpd-script-worker","3",NULL};
		execv(path,arguments);
		_exit(127);
	}
	int status=0;
	bool refused=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		WEXITSTATUS(status)==126;
	check(refused,"a setuid HTTP script worker refuses its private mode");
	unlink(path);
}

static pid_t start_confd(int bus){
	int watch=ipcbus_watch_method(bus,CONF_BUS_PATH,"Get",on_confd_ready,NULL);
	char*const argv[]={"/bin/confd",NULL};
	pid_t child=spawn_program(argv);
	test_wait_while(watch>=0&&child>0&&!confd_up)ipcbus_poll(bus,100);
	if(watch>=0)ipcbus_close(watch);
	return child;
}

static pid_t start_logd(int bus){
	int watch=ipcbus_watch_method(bus,AUX_LOG_PATH,"Write",on_logd_ready,NULL);
	char*const argv[]={"/bin/logd","--console-level","-1",NULL};
	pid_t child=spawn_program(argv);
	test_wait_while(watch>=0&&child>0&&!logd_up)ipcbus_poll(bus,100);
	if(watch>=0)ipcbus_close(watch);
	return child;
}

static bool stop_program(pid_t child){
	int status=0;
	if(child<=0)return false;
	kill(child,SIGTERM);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	return WIFEXITED(status)&&!WEXITSTATUS(status);
}

static void count_httpd_log(const aux_log_record*record,void*opaque){
	(void)opaque;
	if(!strcmp(record->tag,"httpd")){
		log_records++;
		if(strstr(record->message,"\"GET /static/sample.txt HTTP/1.1\""))log_probe_seen=true;
		if(strstr(record->message,HTTPD_TEST_LOG_QUERY))log_query_leak=true;
	}
}

static void print_httpd_log(const aux_log_record*record,void*opaque){
	(void)opaque;
	if(!strcmp(record->tag,"httpd"))
		printf("httpd selftest: log %d: %s\n",record->level,record->message);
}

typedef struct timeout_log_wait{
	const char*message;
	bool seen;
}timeout_log_wait;

typedef struct timeout_error_log_wait{
	const char*reason;
	bool seen;
}timeout_error_log_wait;

static void match_timeout_log(const aux_log_record*record,void*opaque){
	timeout_log_wait*wait=opaque;
	if(!strcmp(record->message,wait->message))wait->seen=true;
}

static void match_timeout_error_log(const aux_log_record*record,void*opaque){
	timeout_error_log_wait*wait=opaque;
	if(!strcmp(record->tag,"httpd")&&strstr(record->message,wait->reason))wait->seen=true;
}

static bool wait_timeout_log(int bus,aux_log_query*query,const char*message,
	unsigned timeout_ms){
	uint64_t deadline=now_ms()+timeout_ms;
	do{
		timeout_log_wait wait={.message=message};
		uint64_t lost=0;
		(void)aux_log_read(bus,query,match_timeout_log,&wait,&lost);
		if(wait.seen)return true;
		usleep(10000);
	}while(now_ms()<deadline);
	return false;
}

static bool wait_timeout_error_log(int bus,const char*reason,unsigned timeout_ms){
	aux_log_query query={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="httpd"};
	uint64_t deadline=now_ms()+timeout_ms;
	do{
		timeout_error_log_wait wait={.reason=reason};
		uint64_t lost=0;
		(void)aux_log_read(bus,&query,match_timeout_error_log,&wait,&lost);
		if(wait.seen)return true;
		usleep(10000);
	}while(now_ms()<deadline);
	return false;
}

static bool fixture_files(void){
	static const char js[]=
		"const r=sys.call(\"http.request\");"
		"sys.call(\"http.response\",{status:200,"
		"headers:{\"Content-Type\":\"text/plain\"},"
		"body:\"js:\"+r.path});\n";
	static const char lua[]=
		"local r=sys.call(\"http.request\")\n"
		"sys.call(\"http.response\",{status=200,"
		"headers={[\"Content-Type\"]=\"text/plain\"},body=r.body})\n";
#ifdef CONFIG_SCRIPT_MICROPYTHON
	static const char python[]=
		"import sys\n"
		"sys.call(\"http.response\",{\"status\":200,"
		"\"headers\":{\"Content-Type\":\"text/plain\"},"
		"\"body\":\"py-engine\"})\n";
#endif
	static const char slow[]="while (true) {}\n";
	static const char timeout_close[]=
		"#include<script-sys.h>\n"
		"#include<string.h>\n"
		"static int event(sys_context*c,const char*message){\n"
		"\tsys_value*args[3]={0},*out=0;\n"
		"\targs[0]=sys.integer(c,6);\n"
		"\targs[1]=sys.string(c,\"httpd-timeout\",13);\n"
		"\targs[2]=sys.string(c,message,strlen(message));\n"
		"\tif(!args[0]||!args[1]||!args[2])return 1;\n"
		"\tint rc=sys.call(c,\"log\",3,args,&out);\n"
		"\tif(out)sys.drop(c,out);\n"
		"\tfor(unsigned i=0;i<3;i++)sys.drop(c,args[i]);\n"
		"\treturn rc;\n"
		"}\n"
		"static int present(sys_context*c,const char*path,const char*expected){\n"
		"\tsys_value*arg=sys.string(c,path,strlen(path)),*out=0;\n"
		"\tconst void*data=NULL;size_t length=0,wanted=strlen(expected);\n"
		"\tint found=0;\n"
		"\tif(!arg)return 0;\n"
		"\tint rc=sys.call(c,\"conf.get\",1,&arg,&out);\n"
		"\tif(!rc&&sys.bytes(c,out,&data,&length)==0&&length==wanted&&\n"
		"\t\t!memcmp(data,expected,wanted))found=1;\n"
		"\tif(out)sys.drop(c,out);\n"
		"\tsys.drop(c,arg);\n"
		"\treturn found;\n"
		"}\n"
		"int script_main(sys_context*c){\n"
		"\t(void)c;\n"
		"\tif(event(c,\"ready\"))return 1;\n"
		"\twhile(!present(c,\"/network/secret\",\"go\"))\n"
		"\t\tfor(volatile unsigned i=0;i<10000;i++);\n"
		"\tif(event(c,\"done\"))return 2;\n"
		"\treturn 3;\n"
		"}\n";
	static const char timeout_early[]=
		"#include<script-sys.h>\n"
		"#include<string.h>\n"
		"static int event(sys_context*c){\n"
		"\tsys_value*args[3]={0},*out=0;\n"
		"\targs[0]=sys.integer(c,6);\n"
		"\targs[1]=sys.string(c,\"httpd-timeout-early\",19);\n"
		"\targs[2]=sys.string(c,\"early\",5);\n"
		"\tif(!args[0]||!args[1]||!args[2])return 1;\n"
		"\tint rc=sys.call(c,\"log\",3,args,&out);\n"
		"\tif(out)sys.drop(c,out);\n"
		"\tfor(unsigned i=0;i<3;i++)sys.drop(c,args[i]);\n"
		"\treturn rc;\n"
		"}\n"
		"int script_main(sys_context*c){return event(c);}\n";
	static const char timeout_large[]=
		"#include<script-sys.h>\n"
		"#include<string.h>\n"
		"static unsigned char body[70000];\n"
		"static int event(sys_context*c,const char*message){\n"
		"\tsys_value*args[3]={0},*out=0;\n"
		"\targs[0]=sys.integer(c,6);\n"
		"\targs[1]=sys.string(c,\"httpd-timeout\",13);\n"
		"\targs[2]=sys.string(c,message,strlen(message));\n"
		"\tif(!args[0]||!args[1]||!args[2])return 1;\n"
		"\tint rc=sys.call(c,\"log\",3,args,&out);\n"
		"\tif(out)sys.drop(c,out);\n"
		"\tfor(unsigned i=0;i<3;i++)sys.drop(c,args[i]);\n"
		"\treturn rc;\n"
		"}\n"
		"static int present(sys_context*c){\n"
		"\tsys_value*arg=sys.string(c,\"/network/secret\",15),*out=0;\n"
		"\tconst void*data=NULL;size_t length=0;int found=0;\n"
		"\tif(!arg)return 0;\n"
		"\tint rc=sys.call(c,\"conf.get\",1,&arg,&out);\n"
		"\tif(!rc&&sys.bytes(c,out,&data,&length)==0&&length==4&&\n"
		"\t\t!memcmp(data,\"wait\",4))found=1;\n"
		"\tif(out)sys.drop(c,out);sys.drop(c,arg);return found;\n"
		"}\n"
		"int script_main(sys_context*c){\n"
		"\tsys_value*response,*args[1],*out=0;\n"
		"\tif(event(c,\"large-ready\"))return 1;\n"
		"\twhile(!present(c))for(volatile unsigned i=0;i<10000;i++);\n"
		"\tmemset(body,'x',sizeof(body));\n"
		"\tif(event(c,\"large-done\"))return 2;\n"
		"\tresponse=sys.map(c);if(!response)return 3;\n"
		"\tif(sys.set(c,response,\"status\",sys.integer(c,200))||\n"
		"\t\tsys.set(c,response,\"body\",sys.string(c,(const char*)body,sizeof(body))))\n"
		"\t\treturn 4;\n"
		"\targs[0]=response;\n"
		"\tif(sys.call(c,\"http.response\",1,args,&out))return 5;\n"
		"\tif(out)sys.drop(c,out);sys.drop(c,response);return 0;\n"
		"}\n";
	static const char memory[]=
		"\"x\".repeat(64*1024*1024);"
		"sys.call(\"http.response\",{status:200,body:\"allocated\"});\n";
	static const char deny[]=
		"try { var v=sys.call(\"conf.get\",\"/network/secret\");"
		"sys.call(\"http.response\",{status:200,body:\"leaked\"}); }"
		"catch (e) { sys.call(\"http.response\",{status:403,body:\"denied\"}); }\n";
	static const char allow[]=
		"try { var v=sys.call(\"conf.get\",\"/network/secret\");"
		"sys.call(\"http.response\",{status:200,body:v}); }"
		"catch (e) { sys.call(\"http.response\",{status:403,body:\"denied\"}); }\n";
	static const char large[]=
		"sys.call(\"http.response\",{status:200,body:\"x\".repeat(2048)});\n";
	static const char no_content[]=
		"sys.call(\"http.response\",{status:204,body:\"must-not-be-sent\"});\n";
	static const char not_modified[]=
		"sys.call(\"http.response\",{status:304,body:\"must-not-be-sent\"});\n";
	static const char c[]=
		"#include<script-sys.h>\n"
		"int script_main(sys_context*c){\n"
		"\tsys_value*response=sys.map(c),*headers=sys.map(c),*args[1],*out=0;\n"
		"\tif(!response||!headers)return 1;\n"
		"\tif(sys.set(c,response,\"status\",sys.integer(c,200)))return 2;\n"
		"\tif(sys.set(c,headers,\"Content-Type\",sys.string(c,\"text/plain\",10)))return 3;\n"
		"\tif(sys.set(c,response,\"headers\",headers))return 4;\n"
		"\tif(sys.set(c,response,\"body\",sys.string(c,\"c-engine\",8)))return 5;\n"
		"\targs[0]=response;\n"
		"\tif(sys.call(c,\"http.response\",1,args,&out))return 6;\n"
		"\tif(out)sys.drop(c,out);\n"
		"\treturn 0;\n"
		"}\n";
	static const char uid[]=
		"#include<script-sys.h>\n"
		"#include<stdio.h>\n"
		"#include<string.h>\n"
		"int script_main(sys_context*c){\n"
		"\tFILE*file=fopen(\"" HTTPD_TEST_ROOT "/root-only\",\"r\");\n"
		"\tconst char*text=file?\"privileged\":\"unprivileged\";\n"
		"\tsys_value*response=sys.map(c),*args[1],*out=0;\n"
		"\tif(file)fclose(file);\n"
		"\tif(!response)return 1;\n"
		"\tif(sys.set(c,response,\"status\",sys.integer(c,200))||\n"
		"\t\tsys.set(c,response,\"body\",sys.string(c,text,strlen(text))))return 2;\n"
		"\targs[0]=response;\n"
		"\tif(sys.call(c,\"http.response\",1,args,&out))return 3;\n"
		"\tif(out)sys.drop(c,out);\n"
		"\treturn 0;\n"
		"}\n";
	static const char fds[]=
		"#include<script-sys.h>\n"
		"#include<string.h>\n"
		"#define F_GETFD 1\n"
		"int fcntl(int fd,int command,...);\n"
		"int script_main(sys_context*c){\n"
		"\tconst char*text=fcntl(511,F_GETFD)<0?\"closed\":\"inherited\";\n"
		"\tsys_value*response=sys.map(c),*args[1],*out=0;\n"
		"\tif(!response)return 1;\n"
		"\tif(sys.set(c,response,\"status\",sys.integer(c,200))||\n"
		"\t\tsys.set(c,response,\"body\",sys.string(c,text,strlen(text))))return 2;\n"
		"\targs[0]=response;\n"
		"\tif(sys.call(c,\"http.response\",1,args,&out))return 3;\n"
		"\tif(out)sys.drop(c,out);\n"
		"\treturn 0;\n"
		"}\n";
	static const char isolate[]=
		"#include<script-sys.h>\n"
		"#include<stdio.h>\n"
		"#include<stdlib.h>\n"
		"#include<string.h>\n"
		"int script_main(sys_context*c){\n"
		"\tconst char*marker=getenv(\"HTTPD_TEST_INHERITED_MARKER\");\n"
		"\tconst char*path=getenv(\"PATH\");\n"
		"\tconst char*text=marker?\"leaked\":path&&!strcmp(path,\"/bin\")?\"clean\":\"bad\";\n"
		"\tsys_value*response=sys.map(c),*args[1],*out=0;\n"
		"\tif(!response)return 1;\n"
		"\tif(sys.set(c,response,\"status\",sys.integer(c,200))||\n"
		"\t\tsys.set(c,response,\"body\",sys.string(c,text,strlen(text))))return 2;\n"
		"\targs[0]=response;\n"
		"\tif(sys.call(c,\"http.response\",1,args,&out))return 3;\n"
		"\tif(out)sys.drop(c,out);\n"
		"\treturn 0;\n"
		"}\n";
	bool ok=make_directory("/tmp")&&make_directory(HTTPD_TEST_ROOT)&&
		make_directory(HTTPD_SLOW_ROOT)&&
		make_directory(HTTPD_TEST_ROOT "/www")&&
		write_fixture(HTTPD_TEST_ROOT "/www/index.html","<h1>index</h1>\n")&&
		write_fixture(HTTPD_TEST_ROOT "/www/sample.txt","Static file\n")&&
		write_fixture(HTTPD_TEST_ROOT "/secret.txt","outside-secret\n")&&
		write_fixture(HTTPD_TEST_ROOT "/js.js",js)&&
		write_fixture(HTTPD_TEST_ROOT "/basic.lua",lua)&&
#ifdef CONFIG_SCRIPT_MICROPYTHON
		write_fixture(HTTPD_TEST_ROOT "/token.py",python)&&
#endif
		write_fixture(HTTPD_TEST_ROOT "/slow.js",slow)&&
		write_fixture(HTTPD_TEST_ROOT "/timeout-close.c",timeout_close)&&
		write_fixture(HTTPD_TEST_ROOT "/timeout-early.c",timeout_early)&&
		write_fixture(HTTPD_TEST_ROOT "/timeout-large.c",timeout_large)&&
		write_fixture(HTTPD_TEST_ROOT "/memory.js",memory)&&
		write_fixture(HTTPD_TEST_ROOT "/deny.js",deny)&&
		write_fixture(HTTPD_TEST_ROOT "/allow.js",allow)&&
		write_fixture(HTTPD_TEST_ROOT "/large.js",large)&&
		write_fixture(HTTPD_TEST_ROOT "/no-content.js",no_content)&&
		write_fixture(HTTPD_TEST_ROOT "/not-modified.js",not_modified)&&
		write_fixture(HTTPD_TEST_ROOT "/handler.c",c)&&
		write_fixture(HTTPD_TEST_ROOT "/uid.c",uid)&&
		write_fixture(HTTPD_TEST_ROOT "/fds.c",fds)&&
		write_fixture(HTTPD_TEST_ROOT "/isolate.c",isolate)&&
		write_fixture(HTTPD_TEST_ROOT "/root-only","private\n")&&
		chmod(HTTPD_TEST_ROOT "/root-only",0600)==0;
	int large_fd=open(HTTPD_TEST_ROOT "/www/large.bin",
		O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	bool large_ok=large_fd>=0&&ftruncate(large_fd,4*1024*1024)==0;
	if(!large_ok)printf("httpd selftest: fixture large.bin: %s\n",strerror(errno));
	ok=ok&&large_ok;
	if(large_fd>=0)close(large_fd);
	unlink(HTTPD_TEST_ROOT "/www/escape");
	unlink(HTTPD_TEST_ROOT "/www/outside");
	unlink(HTTPD_TEST_ROOT "/www/socket");
	bool links=symlink(HTTPD_TEST_ROOT "/secret.txt",HTTPD_TEST_ROOT "/www/escape")==0&&
		symlink(HTTPD_TEST_ROOT,HTTPD_TEST_ROOT "/www/outside")==0&&
		make_socket_file(HTTPD_TEST_ROOT "/www/socket");
	if(!links)printf("httpd selftest: fixture non-regular: %s\n",strerror(errno));
	ok=ok&&links;
	return ok;
}

static void test_static_and_range(void){
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/ HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==200&&
		response_a.body&&strstr((char*)response_a.body,"index"),
		"directory index is served");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET //static//sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
		false,&response_a)==0&&response_a.status==200&&response_a.length==12,
		"repeated path slashes are normalized");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET // HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==200&&response_a.body&&
		!strcmp((char*)response_a.body,"js:/"),"a root of repeated slashes normalizes to one");
	bool mime_ok=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
		false,&response_a)==0&&response_a.status==200&&
		header_equals(&response_a,"Content-Type","text/plain")&&
		header_equals(&response_a,"X-Httpd-Test","route")&&
		header_equals(&response_a,"Access-Control-Allow-Origin","*");
	if(!mime_ok)dump_response("mime", &response_a);
	check(mime_ok,"MIME registry and configured headers apply");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"HEAD /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",true,
		&response_a)==0&&response_a.status==200&&response_a.length==0&&
		header_equals(&response_a,"Content-Length","12"),"HEAD returns headers only");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nRange: bytes=0-5\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==206&&
		response_a.length==6&&!memcmp(response_a.body,"Static",6)&&
		header_equals(&response_a,"Content-Range","bytes 0-5/12"),
		"static byte range returns 206");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nRange: bytes=99-100\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==416,
		"unsatisfiable range returns 416");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nRange: bytes=-100\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==206&&
		response_a.length==12&&header_equals(&response_a,"Content-Range","bytes 0-11/12"),
		"oversized suffix range returns the whole file");
	check(request_endpoint(HTTPD_TEST_IPV6,HTTPD_TEST_PORT6,
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==200&&
		header_equals(&response_a,"Content-Type","text/plain"),
		"IPv6 listener serves static content");
}

#ifdef CONFIG_FUSE_FS
static void slow_getattr(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){
	struct stat status={
		.st_ino=ino,
		.st_mode=ino==1?S_IFDIR|0755:S_IFREG|0444,
		.st_size=ino==1?0:HTTPD_SLOW_SIZE,
		.st_nlink=1,
	};
	(void)fi;fuse_reply_attr(req,&status,0);
}

static void slow_lookup(fuse_req_t req,fuse_ino_t parent,const char*name){
	struct fuse_entry_param entry={
		.ino=2,
		.attr={
			.st_ino=2,
			.st_mode=S_IFREG|0444,
			.st_size=HTTPD_SLOW_SIZE,
			.st_nlink=1,
		},
	};
	(void)parent;
	if(!strcmp(name,"slow.bin"))fuse_reply_entry(req,&entry);
	else fuse_reply_err(req,ENOENT);
}

static void slow_open(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi){
	if(ino!=2)return(void)fuse_reply_err(req,EISDIR);
	fi->direct_io=1;
	fuse_reply_open(req,fi);
}

static void slow_read(fuse_req_t req,fuse_ino_t ino,size_t size,off_t offset,
	struct fuse_file_info*fi){
	static char buffer[HTTPD_SLOW_READ];
	(void)fi;
	if(ino!=2||offset<0)return(void)fuse_reply_err(req,EIO);
	if((size_t)offset>=HTTPD_SLOW_SIZE)return(void)fuse_reply_buf(req,NULL,0);
	size_t length=HTTPD_SLOW_SIZE-(size_t)offset;
	if(length>size)length=size;
	if(length>sizeof(buffer))length=sizeof(buffer);
	memset(buffer,'s',length);
	fuse_reply_buf(req,buffer,length);
}

static const struct fuse_lowlevel_ops slow_ops={
	.getattr=slow_getattr,
	.lookup=slow_lookup,
	.open=slow_open,
	.read=slow_read,
};

static pid_t start_slow_fuse(void){
	int ready[2];
	pid_t child;
	char value=0;
	if(pipe(ready)<0)return -1;
	fflush(stdout);child=fork();
	if(child<0){close(ready[0]);close(ready[1]);return -1;}
	if(!child){
		struct fuse_args args=FUSE_ARGS_INIT(0,NULL);
		struct fuse_session*session;
		close(ready[0]);
		session=fuse_session_new(&args,&slow_ops,sizeof(slow_ops),NULL);
		if(!session||fuse_session_mount(session,HTTPD_SLOW_ROOT)<0)_exit(90);
		(void)write(ready[1],"R",1);
		close(ready[1]);
		int result=fuse_session_loop(session);
		fuse_session_destroy(session);
		_exit(result?91:0);
	}
	close(ready[1]);
	bool mounted=read(ready[0],&value,1)==1&&value=='R';
	close(ready[0]);
	if(!mounted){
		if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
		return -1;
	}
	return child;
}

static void test_static_short_read(void){
	static const char requests[]=
		"GET /slowfile/slow.bin HTTP/1.1\r\nHost: test\r\n\r\n"
		"GET /slowfile/slow.bin HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	static test_reader reader;
	pid_t daemon=start_slow_fuse();
	int status=0,fd=-1;
	bool ok=false;
	check(daemon>0,"mount a file system with short reads");
	if(daemon<0)return;
	fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	if(fd>=0&&send_all(fd,requests,sizeof(requests)-1)){
		reader=(test_reader){.fd=fd};
		ok=read_response(&reader,false,&response_a)==0&&response_a.status==200&&
			response_a.length==HTTPD_SLOW_SIZE;
		if(!ok)dump_response("short read first",(&response_a));
		if(ok){
			ok=read_response(&reader,false,&response_b)==0&&response_b.status==200&&
				response_b.length==HTTPD_SLOW_SIZE;
			if(!ok)dump_response("short read second",(&response_b));
		}
	}
	check(ok,"short static reads keep keep-alive responses in sequence");
	if(fd>=0)close(fd);
	(void)umount2(HTTPD_SLOW_ROOT,0);
	kill(daemon,SIGKILL);
	(void)waitpid(daemon,&status,0);
}
#endif

static void test_keepalive_and_scripts(void){
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	check(fd>=0,"open persistent client connection");
	if(fd<0)return;
	check(exchange(fd,"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n\r\n",false,
		&response_a)==0&&response_a.status==200&&response_a.length==12,
		"first keep-alive request succeeds");
	check(exchange(fd,"GET /static/index.html HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_b)==0&&response_b.status==200&&response_b.body&&
		header_equals(&response_a,"Connection","keep-alive"),
		"second request reuses the connection");
	close(fd);
	int script_result=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /custom-js HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a);
	bool script_ok=script_result==0&&response_a.status==200&&response_a.chunked&&
		response_a.body&&!strcmp((char*)response_a.body,"js:/custom-js")&&
		header_equals(&response_a,"Cache-Control","no-store");
	if(!script_ok)dump_response("javascript", &response_a);
	check(script_ok,"JavaScript route returns a chunked response");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /custom-js HTTP/1.0\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==200&&!response_a.chunked&&
		response_a.body&&!strcmp((char*)response_a.body,"js:/custom-js"),
		"HTTP/1.0 responses use Content-Length instead of chunking");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET / HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==200&&response_a.body&&
		!strcmp((char*)response_a.body,"js:/"),"exact root route matches /");
	int chunked_fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	bool chunked_keepalive=chunked_fd>=0&&
		exchange(chunked_fd,"GET /custom-js HTTP/1.1\r\nHost: test\r\n\r\n",false,
			&response_a)==0&&response_a.status==200&&response_a.chunked&&
		exchange(chunked_fd,"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n"
			"Connection: close\r\n\r\n",false,&response_b)==0&&response_b.status==200;
	check(chunked_keepalive,"chunked keep-alive response completes and serves the next request");
	if(chunked_fd>=0)close(chunked_fd);
	int request_fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	static const char chunked_request[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\nTransfer-Encoding: chunked\r\n\r\n"
		"1\r\nx\r\n1\r\nx\r\n1\r\nx\r\n1\r\nx\r\n1\r\nx\r\n0\r\n\r\n";
	bool counted=request_fd>=0&&exchange(request_fd,chunked_request,false,&response_a)==0&&
		response_a.status==200&&exchange(request_fd,chunked_request,false,&response_b)==0&&
		response_b.status==200;
	check(counted,"chunk and metadata limits reset between keep-alive requests");
	if(request_fd>=0)close(request_fd);
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==401&&
		response_header(&response_a,"WWW-Authenticate"),"basic auth rejects missing credentials");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Content-Length: 5\r\nConnection: close\r\n\r\nhello",false,&response_a)==0&&
		response_a.status==200&&response_a.body&&!memcmp(response_a.body,"hello",5),
		"Lua route receives the authenticated request body");
	script_result=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /token HTTP/1.1\r\nHost: test\r\nAuthorization: Bearer sekret\r\n"
		"Connection: close\r\n\r\n",false,&response_a);
	bool token_script_ok=script_result==0&&response_a.status==200&&
		response_a.body&&!strcmp((char*)response_a.body,HTTPD_TEST_TOKEN_BODY);
	if(!token_script_ok)dump_response("token script", &response_a);
	check(token_script_ok,"Script route accepts a bearer token");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /custom-js?bad=% HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
		false,&response_a)==0&&response_a.status==500,
		"truncated query escapes are rejected");
	char padded_token[270]="Bearer sekret";
	memset(padded_token+13,'x',256);
	padded_token[sizeof(padded_token)-1]=0;
	char padded_request[1024];
	snprintf(padded_request,sizeof(padded_request),
		"GET /token HTTP/1.1\r\nHost: test\r\nAuthorization: %s\r\n"
		"Connection: close\r\n\r\n",padded_token);
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,padded_request,false,
		&response_a)==0&&response_a.status==401,
		"token with a 256-byte length difference is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /custom-js HTTP/1.1\r\nHost: test\r\nContent-Length: 0\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==405&&
		header_equals(&response_a,"Allow","GET"),"undeclared method returns 405");
}

static void test_pipelining(void){
	static const char requests[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n\r\n"
		"GET /static/index.html HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	check(fd>=0,"open connection for pipelined requests");
	if(fd<0)return;
	exchange_reader=(test_reader){.fd=fd};
	bool sent=send_all(fd,requests,sizeof(requests)-1);
	bool first=sent&&read_response(&exchange_reader,false,&response_a)==0&&
		response_a.status==200&&response_a.length==12;
	bool second=first&&read_response(&exchange_reader,false,&response_b)==0&&
		response_b.status==200&&response_b.body&&strstr((char*)response_b.body,"index");
	check(second,"two pipelined requests are served in order");
	close(fd);
}

static void test_slowloris(void){
	static const char partial[]="GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nX-Slow: ";
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	check(fd>=0,"open slow request connection");
	if(fd<0)return;
	uint64_t start=now_ms();
	bool closed=false;
	size_t sent=0;
	test_wait_while(!closed&&sent<sizeof(partial)-1){
		ssize_t result=send(fd,partial+sent,1,MSG_NOSIGNAL);
		if(result<=0){closed=true;break;}
		sent++;
		usleep(200000);
		char byte;
		result=recv(fd,&byte,1,MSG_DONTWAIT);
		if(!result||(result<0&&(errno==ECONNRESET||errno==ENOTCONN)))closed=true;
	}
	uint64_t elapsed=now_ms()-start;
	check(closed&&elapsed>=500,"slow header bytes do not refresh the absolute request deadline");
	close(fd);
}

static void test_bad_requests(void){
	char request[2048],*at=request;
	snprintf(request,sizeof(request),
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nX-Large: %*s\r\n"
		"Connection: close\r\n\r\n",1500,"x");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt HTTP/1.1\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==400,"missing Host is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt HTTP/1.1   \r\nHost: test\r\nConnection: close\r\n\r\n",
		false,&response_a)==0&&response_a.status==200,
		"request-line trailing whitespace is stripped");
	static const char nul_header[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nX-Bad: a\0b\r\n"
		"Connection: close\r\n\r\n";
	check(raw_request_endpoint(nul_header,sizeof(nul_header)-1,false,&response_a)==0&&
		response_a.status==400,"NUL bytes in header blocks are rejected");
	static const char nul_chunk[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		"1;x\0y\r\nA\r\n0\r\n\r\n";
	check(raw_request_endpoint(nul_chunk,sizeof(nul_chunk)-1,false,&response_a)==0&&
		response_a.status==400,"NUL bytes in chunk extensions are rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n"
		"Connection: close\r\n\r\n0\r\n\r\n",false,&response_a)==0&&
		response_a.status==400,"repeated Transfer-Encoding is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.0\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n0\r\n\r\n",false,
		&response_a)==0&&response_a.status==400,
		"HTTP/1.0 requests reject chunked transfer encoding");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nHost: test\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&
		response_a.status==400,"duplicate Host headers are rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Content-Length: +4\r\nConnection: close\r\n\r\n",false,&response_a)==0&&
		response_a.status==400,"Content-Length requires decimal digits");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/../secret HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==400,"path traversal is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/%2e%2e/secret.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==400,"encoded dot traversal is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/.%2e/secret.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==400,"mixed encoded dot traversal is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/./sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==400,"dot components are rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/a%2fsample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==400,"encoded slash is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/a%5csample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==400,"encoded backslash is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/escape HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==404,"file symlink escape is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/outside/secret.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==404,"directory symlink escape is rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/socket HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==403&&
		request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_b)==0&&response_b.status==200,
		"non-regular static files are rejected without blocking");
	bool oversized=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,request,false,
		&response_a)==0&&response_a.status==431;
	if(!oversized)dump_response("oversized headers", &response_a);
	check(oversized,"oversized headers return 431");
	at+=snprintf(at,sizeof(request)-(size_t)(at-request),"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n");
	for(unsigned i=0;i<14;i++)at+=snprintf(at,sizeof(request)-(size_t)(at-request),"X-Count-%u: x\r\n",i);
	at+=snprintf(at,sizeof(request)-(size_t)(at-request),"Connection: close\r\n\r\n");
	bool count_ok=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,request,false,
		&response_a)==0&&response_a.status==200;
	if(!count_ok)dump_response("header count", &response_a);
	check(count_ok,"configured header count is accepted");
	at=request;
	at+=snprintf(at,sizeof(request)-(size_t)(at-request),"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n");
	for(unsigned i=0;i<15;i++)at+=snprintf(at,sizeof(request)-(size_t)(at-request),"X-Count-%u: x\r\n",i);
	at+=snprintf(at,sizeof(request)-(size_t)(at-request),"Connection: close\r\n\r\n");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,request,false,
		&response_a)==0&&response_a.status==431,"header count limit is enforced");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\nContent-Length: 2048\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==413,
		"oversized body returns 413");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\n"
		"Connection: close\r\n\r\nzz\r\n",false,&response_a)==0&&response_a.status==400,
		"malformed chunk size returns 400");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		"1;name=value\r\nx\r\n0\r\n\r\n",false,&response_a)==0&&
		response_a.status==200&&response_a.body&&!memcmp(response_a.body,"x",1),
		"valid chunk extensions are accepted");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		"1;=value\r\nx\r\n0\r\n\r\n",false,&response_a)==0&&
		response_a.status==400,"malformed chunk extensions are rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		"0\r\nContent-Length: 5\r\n\r\n",false,&response_a)==0&&
		response_a.status==400,"forbidden trailer fields are rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		"0\r\n Bad: value\r\n\r\n",false,&response_a)==0&&
		response_a.status==400,"malformed trailer lines are rejected");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		"1\r\nx\r\n1\r\ny\r\n1\r\nz\r\n1\r\nw\r\n0\r\n\r\n",false,&response_a)==0&&
		response_a.status==200&&response_a.body&&!memcmp(response_a.body,"xyzw",4),
		"chunks under the metadata limits are accepted");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		"1\r\nx\r\n1\r\nx\r\n1\r\nx\r\n1\r\nx\r\n1\r\nx\r\n1\r\nx\r\n1\r\nx\r\n"
		"1\r\nx\r\n1\r\nx\r\n0\r\n\r\n",false,&response_a)==0&&response_a.status==413,
		"chunk count limit is independent of body size");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
		"1\r\nx\r\n0\r\nX-1: x\r\nX-2: x\r\nX-3: x\r\nX-4: x\r\nX-5: x\r\n\r\n",
		false,&response_a)==0&&response_a.status==431,"trailer count limit is enforced");
	at=request;
	at+=snprintf(at,sizeof(request)-(size_t)(at-request),
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\n"
		"Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n1\r\nx\r\n0\r\nX-Large: ");
	at+=snprintf(at,sizeof(request)-(size_t)(at-request),"%300s","x");
	at+=snprintf(at,sizeof(request)-(size_t)(at-request),"\r\n\r\n");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,request,false,
		&response_a)==0&&response_a.status==413,
		"cumulative trailer bytes are limited independently");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /static/sample.txt HTTP/1.1\r\nHost: test\r\nContent-Length: 0\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==405&&
		header_equals(&response_a,"X-Httpd-Test","route")&&
		header_equals(&response_a,"Access-Control-Allow-Origin","*"),
		"configured headers and CORS apply to errors");
}

static void test_limits_and_permissions(void){
	static httpd_route permission;
	permission.permission_count=1;
	snprintf(permission.permissions[0],sizeof(permission.permissions[0]),"/network");
	check(httpd_script_permission(&permission,"/network/value"),
		"script permissions allow declared descendants");
	check(!httpd_script_permission(&permission,"/network/../system/value"),
		"script permissions reject parent traversal");
	int result=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /slow HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a);
	bool slow_ok=result==0&&response_a.status==504;
	if(!slow_ok)dump_response("slow", &response_a);
	check(slow_ok,"script wall-clock timeout returns 504");
	result=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /slowcap HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a);
	check(result==0&&response_a.status==504,
		"script timeout is capped");
	bool repeated=true;
	for(unsigned i=0;i<5;i++)
		repeated=repeated&&request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			"GET /slow HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
			false,&response_a)==0&&response_a.status==504;
	check(repeated,"sequential script timeouts do not consume worker capacity");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /memory HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status!=200,
		"script memory limit stops an oversized allocation");
	result=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /deny HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a);
	bool deny_ok=result==0&&response_a.status==403&&response_a.body&&
		!strcmp((char*)response_a.body,"denied");
	if(!deny_ok)dump_response("deny", &response_a);
	check(deny_ok,"undeclared confd permission is denied to the script");
	result=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /allow HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a);
	bool allow_ok=result==0&&response_a.status==200&&response_a.body&&
		!strcmp((char*)response_a.body,"allowed-value");
	if(!allow_ok)dump_response("allow", &response_a);
	check(result==0&&!allow_ok&&response_a.status==403,
		"a non-root script cannot access the system namespace");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /large HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==500,
		"response size limit is enforced");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /no-content HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==204&&response_a.length==0&&
		!response_header(&response_a,"Content-Length"),
		"script 204 responses omit the body and Content-Length");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /not-modified HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==304&&response_a.length==0&&
		!response_header(&response_a,"Content-Length"),
		"script 304 responses omit the body and Content-Length");
	if(!access("/usr/lib/script/libtcc1.a",R_OK)){
		check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			"GET /c HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
			&response_a)==0&&response_a.status==200&&response_a.body&&
			!strcmp((char*)response_a.body,"c-engine"),"trusted C route runs");
		check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			"GET /c-denied HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
			&response_a)==0&&response_a.status==403,"untrusted C route is refused");
	}else{
		skip("trusted C route needs the TinyCC runtime");
		skip("untrusted C route needs the TinyCC runtime");
	}
}

static void test_script_timeout_close(int bus,pid_t httpd){
	static const char gate[]="/network/secret";
	static const char early_request[]=
		"GET /timeout-early HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	static const char request[]=
		"GET /timeout-close HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	check(httpd_script_read_error(EPIPE,1000,1001)==ETIMEDOUT&&
		httpd_script_read_error(EPIPE,1000,1000)==ETIMEDOUT&&
		httpd_script_read_error(EPIPE,1000,999)==EPIPE,
		"a worker EOF after the deadline is a timeout");
	check(httpd_script_read_error(ECONNRESET,1000,1001)==ETIMEDOUT&&
		httpd_script_read_error(EFBIG,1000,1001)==EFBIG&&
		httpd_script_read_error(EPROTO,1000,1001)==EPROTO,
		"only EOF-like errors become timeouts after the deadline");
	aux_log_query logs={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="httpd-timeout"};
	uint64_t lost=0;
	(void)aux_log_read(bus,&logs,NULL,NULL,&lost);
	bool configured=config_timeout_close(bus);
	check(configured,"publish a script that closes after its deadline");
	bool armed=conf_set(bus,CONF_NAMESPACE_SYSTEM,gate,
		ipcbus_value_string("wait"))==0;
	bool early_ok=false;
	if(configured){
		early_ok=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,early_request,
			false,&response_a)==0&&response_a.status==500;
		if(!early_ok)dump_response("timeout early",&response_a);
	}
	check(configured&&early_ok,"a worker EOF before the deadline remains an error");
	int fd=-1;
	bool sent=false,running=false,stopped=false,released=false,closed=false,responded=false;
	uint64_t ready_at=0;
	if(configured){
		fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
		sent=fd>=0&&send_all(fd,request,strlen(request));
		running=sent&&wait_timeout_log(bus,&logs,"ready",15000);
		if(running)ready_at=now_ms();
		if(running){
			int status=0;
			stopped=kill(httpd,SIGSTOP)==0;
			if(stopped){
				while(waitpid(httpd,&status,WUNTRACED)<0&&errno==EINTR);
				stopped=WIFSTOPPED(status);
			}
		}
		if(running&&stopped){
			while(now_ms()<ready_at+HTTPD_TEST_TIMEOUT_CLOSE_MS)usleep(10000);
			released=conf_set(bus,CONF_NAMESPACE_SYSTEM,gate,
				ipcbus_value_string("go"))==0;
			closed=released&&wait_timeout_log(bus,&logs,"done",20000);
		}
		if(stopped)kill(httpd,SIGCONT);
		if(sent){
			exchange_reader=(test_reader){.fd=fd};
			responded=read_response(&exchange_reader,false,&response_a)==0;
		}
		if(!responded||response_a.status!=504)dump_response("timeout close",&response_a);
	}
	if(!(configured&&armed&&sent&&running&&stopped&&released&&closed&&responded&&
		response_a.status==504))
		printf("httpd selftest: timeout close state configured=%d armed=%d sent=%d running=%d "
			"stopped=%d released=%d closed=%d responded=%d status=%d\n",
			configured,armed,sent,running,stopped,released,closed,responded,response_a.status);
	check(configured&&armed&&sent&&running&&stopped&&released&&closed&&responded&&
		response_a.status==504,"script timeout wins when the worker closes after the deadline");
	if(fd>=0)close(fd);
	(void)conf_set(bus,CONF_NAMESPACE_SYSTEM,gate,ipcbus_value_string("allowed-value"));
	check(config_with_extra(bus,false),"restore routes after the timeout close race");
}

static void test_script_timeout_large(int bus,pid_t httpd){
	static const char gate[]="/network/secret";
	static const char request[]=
		"GET /timeout-large HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	aux_log_query logs={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="httpd-timeout"};
	uint64_t lost=0,ready_at=0;
	int fd=-1;
	bool configured=config_timeout_close(bus);
	bool armed=conf_set(bus,CONF_NAMESPACE_SYSTEM,gate,
		ipcbus_value_string("wait"))==0;
	bool sent=false,ready=false,stopped=false,released=false,finished=false,responded=false;
	(void)aux_log_read(bus,&logs,NULL,NULL,&lost);
	check(configured,"publish a script route that returns an oversized response");
	check(configured&&armed,"gate the oversized response fixture");
	if(configured&&armed){
		fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
		sent=fd>=0&&send_all(fd,request,strlen(request));
		ready=sent&&wait_timeout_log(bus,&logs,"large-ready",15000);
		if(ready)ready_at=now_ms();
		if(ready){
			int status=0;
			stopped=kill(httpd,SIGSTOP)==0;
			if(stopped){
				while(waitpid(httpd,&status,WUNTRACED)<0&&errno==EINTR);
				stopped=WIFSTOPPED(status);
			}
		}
		if(ready&&stopped){
			released=conf_set(bus,CONF_NAMESPACE_SYSTEM,gate,
				ipcbus_value_string("go"))==0;
			finished=released&&wait_timeout_log(bus,&logs,"large-done",20000);
			while(now_ms()<ready_at+HTTPD_TEST_TIMEOUT_CLOSE_MS)usleep(10000);
		}
		if(stopped)kill(httpd,SIGCONT);
		if(sent){
			exchange_reader=(test_reader){.fd=fd};
			responded=read_response(&exchange_reader,false,&response_a)==0;
		}
		if(!responded||response_a.status!=500)
			dump_response("deadline oversized frame",&response_a);
	}
	check(configured&&armed&&sent&&ready&&stopped&&released&&finished&&responded&&
		response_a.status==500,
		"an oversized worker frame near the deadline remains an HTTP 500");
	check(response_a.status==500&&
		wait_timeout_error_log(bus,"timeout-large.c: File too large",1000),
		"an oversized worker frame keeps its error reason in the log");
	if(fd>=0)close(fd);
	(void)conf_set(bus,CONF_NAMESPACE_SYSTEM,gate,ipcbus_value_string("allowed-value"));
	check(config_with_extra(bus,false),"restore routes after the oversized frame test");
}

static void test_body_preflight(int bus){
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"OPTIONS /basic HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==204,
		"authenticated CORS preflight is answered");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nContent-Length: 4\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==401,
		"authentication failure is returned before the request body");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /static/sample.txt HTTP/1.1\r\nHost: test\r\nContent-Length: 4\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==405,
		"method failure is returned before the request body");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /missing HTTP/1.1\r\nHost: test\r\nContent-Length: 4\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==404,
		"route failure is returned before the request body");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"OPTIONS /basic HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==401,
		"CORS preflight requires authentication");
	check(config_with_extra(bus,false),"reset auth throttle state");
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	static const char header[]="POST /basic HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\nContent-Length: 5\r\n"
		"Expect: 100-continue\r\nConnection: close\r\n\r\n";
	bool interim=fd>=0&&send_all(fd,header,sizeof(header)-1);
	char line[512];
	exchange_reader=(test_reader){.fd=fd};
	interim=interim&&reader_line(&exchange_reader,line,sizeof(line))==0&&
		!strcmp(line,"HTTP/1.1 100 Continue")&&
		reader_line(&exchange_reader,line,sizeof(line))==0&&!line[0]&&
		send_all(fd,"hello",5);
	bool complete=interim&&read_response(&exchange_reader,false,&response_a)==0&&
		response_a.status==200&&response_a.body&&!memcmp(response_a.body,"hello",5);
	if(!complete)printf("httpd selftest: 100 continue: interim %d line %s errno %s\n",
		interim,line,strerror(errno));
	if(!complete)dump_response("100 continue",&response_a);
	check(complete,"100 Continue is sent before an accepted request body");
	if(fd>=0)close(fd);
}

static void expect_error_closes(const char*request,size_t length,int status,
	const char*name){
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	bool ok=fd>=0&&send_all(fd,request,length);
	exchange_reader=(test_reader){.fd=fd};
	ok=ok&&read_response(&exchange_reader,false,&response_a)==0&&
		response_a.status==status&&reader_closed(&exchange_reader);
	check(ok,name);
	if(fd>=0)close(fd);
}

static void test_early_error_connections(void){
	static const char smuggled[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n\r\n";
	static const char not_found[]=
		"POST /missing HTTP/1.1\r\nHost: test\r\nContent-Length: 64\r\n\r\n";
	static const char too_large[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\nContent-Length: 2048\r\n\r\n";
	static const char bad_chunk[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\nTransfer-Encoding: chunked\r\n\r\nz\r\n";
	char request[1024];
	size_t used=snprintf(request,sizeof(request),"%s%s",not_found,smuggled);
	expect_error_closes(request,used,404,
		"route errors close before an unread body can be reinterpreted");
	used=snprintf(request,sizeof(request),"%s%s",too_large,smuggled);
	expect_error_closes(request,used,413,
		"body-limit errors close before an unread body can be reinterpreted");
	used=snprintf(request,sizeof(request),"%s%s",bad_chunk,smuggled);
	expect_error_closes(request,used,400,
		"chunk errors close before a smuggled request can be answered");
}

static void test_connection_limits(int bus){
	check(config_connection_limits(bus),"publish connection request limits");
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	bool first=fd>=0&&exchange(fd,"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n\r\n",
		false,&response_a)==0&&response_a.status==200;
	bool reused=first&&exchange(fd,"GET /static/index.html HTTP/1.1\r\nHost: test\r\n"
		"Connection: close\r\n\r\n",false,&response_b)==0;
	check(first&&!reused,"maximum requests per connection is enforced");
	if(fd>=0)close(fd);
	usleep(200000);
	int occupied=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	usleep(200000);
	int blocked=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	static const char request[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	bool rejected=blocked>=0&&send_all(blocked,request,sizeof(request)-1);
	test_wait_while(rejected){
		struct pollfd event={.fd=blocked,.events=POLLIN|POLLHUP};
		int ready=test_wait_poll(&event,1,-1);
		if(ready<0&&errno==EINTR)continue;
		if(ready<=0){rejected=false;break;}
		char byte;
		ssize_t got=recv(blocked,&byte,1,MSG_DONTWAIT);
		if(!got||(got<0&&(errno==ECONNRESET||errno==ENOTCONN)))break;
		if(got<0&&(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR))continue;
		rejected=false;
	}
	check(occupied>=0&&rejected,"per-address connection limit is enforced");
	bool alias=local_alias("127.0.0.2",true);
	enum{EXCESS=24};
	int excess[EXCESS];
	unsigned excess_count=0;
	for(;excess_count<EXCESS;excess_count++){
		excess[excess_count]=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
		if(excess[excess_count]<0)break;
	}
	bool other=alias&&request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,"127.0.0.2",
		request,false,&response_a)==0&&response_a.status==200;
	check(excess_count==EXCESS&&other,
		"one over-cap address does not stall other clients");
	for(unsigned i=0;i<excess_count;i++)close(excess[i]);
	local_alias("127.0.0.2",false);
	if(blocked>=0)close(blocked);
	if(occupied>=0)close(occupied);
	check(config_with_extra(bus,false),"restore connection policy");
}

static void test_accept_exhaustion(void){
	enum{CLIENTS=40};
	int clients[CLIENTS],opened=0;
	for(int i=0;i<CLIENTS;i++){
		clients[i]=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
		if(clients[i]<0)break;
		opened++;
	}
	usleep(500000);
	for(int i=0;i<opened;i++)close(clients[i]);
	usleep(1500000);
	bool recovered=wait_status("GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n"
		"Connection: close\r\n\r\n",200,10000);
	check(opened>=HTTPD_TEST_NOFILE/2&&recovered,
		"httpd backs off EMFILE and resumes accepting");
}

/* Count the burst sockets that the server kept open and the ones it shed. */
static void burst_counts(int*flood,int count,unsigned*open,unsigned*closed){
	*open=*closed=0;
	for(int i=0;i<count;i++){
		char byte;
		ssize_t got=recv(flood[i],&byte,1,MSG_DONTWAIT);
		if(got>0)continue;
		if(!got){(*closed)++;continue;}
		if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR){(*open)++;continue;}
		(*closed)++;
	}
}

static void test_accept_burst(int bus,pid_t httpd){
	enum{FLOOD=HTTPD_ACCEPT_BURST+4,RETAINED=8};
	static const char request[]=
		"GET /slowburst HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	static const char ready_request[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n\r\n";
	bool alias=local_alias("127.0.0.3",true);
	bool enabled=config_io_observe(bus,true);
	drain_server_events();
	int control=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	int flood[FLOOD],opened=0;
	bool ready=enabled&&alias&&control>=0&&exchange(control,ready_request,false,&response_a)==0&&
		response_a.status==200;
	drain_server_events();
	bool stopped=ready&&kill(httpd,SIGSTOP)==0;
	if(stopped){
		int status=0;
		while(waitpid(httpd,&status,WUNTRACED)<0&&errno==EINTR);
		stopped=WIFSTOPPED(status);
	}
	drain_server_events();
	for(;stopped&&opened<FLOOD;opened++){
		flood[opened]=alias?connect_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			"127.0.0.3"):-1;
		if(flood[opened]<0)break;
	}
	bool sent=stopped&&opened==FLOOD&&
		send_all(control,request,strlen(request));
	if(stopped)kill(httpd,SIGCONT);
	/*
	 * The established client must be served even though the burst filled
	 * the accept queue, and the connections beyond the per-address limit
	 * must be shed instead of being kept open.
	 */
	bool ordered=sent&&enabled&&burst_order_is_fair(10000U);
	bool served=ordered&&response_wait(control,&response_a,1000U)&&response_a.status==504;
	unsigned open=0,closed=0;
	uint64_t deadline=now_ms()+5000U;
	while(closed<FLOOD-RETAINED&&sent&&now_ms()<deadline){
		burst_counts(flood,opened,&open,&closed);
		if(closed>=FLOOD-RETAINED)break;
		usleep(10000);
	}
	burst_counts(flood,opened,&open,&closed);
	bool disabled=config_io_observe(bus,false);
	if(!served||closed<FLOOD-RETAINED||open>RETAINED)
		printf("httpd selftest: accept burst ordered %d served %d status %d open %u closed %u enabled %d disabled %d\n",
			ordered,served,response_a.status,open,closed,enabled,disabled);
	check(opened==FLOOD&&ordered&&served&&closed>=FLOOD-RETAINED&&
		open>0&&open<=RETAINED&&disabled,
		"an accept burst does not starve established clients");
	for(int i=0;i<opened;i++)close(flood[i]);
	if(control>=0)close(control);
	check(wait_status("GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n"
		"Connection: close\r\n\r\n",200,5000),"httpd recovers after the accept burst");
	local_alias("127.0.0.3",false);
}

static void test_pending_request_while_busy(void){
	/*
	 * The slow socket is accepted first, so the daemon works on it before
	 * the control connection in the same poll cycle.  A request that
	 * arrives while the script runs must still be answered instead of
	 * being dropped with the expired keepalive.  A separate source
	 * address keeps the per-address limit of the burst test out of the
	 * way.
	 */
	static const char ready_request[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n\r\n";
	static const char slow_request[]=
		"GET /slowcap HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	bool alias=local_alias("127.0.0.2",true);
	int slow=alias?connect_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"127.0.0.2"):-1;
	usleep(100000);
	int control=alias?connect_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"127.0.0.2"):-1;
	bool ready=control>=0&&exchange(control,ready_request,false,&response_a)==0&&
		response_a.status==200;
	bool started=ready&&slow>=0&&send_all(slow,slow_request,strlen(slow_request));
	usleep(800000);
	bool sent=started&&send_all(control,ready_request,strlen(ready_request));
	bool answered=sent&&response_wait(control,&response_b,10000)&&
		response_b.status==200;
	if(!answered)printf("httpd selftest: pending request answered %d status %d errno %s\n",
		answered,response_b.status,strerror(errno));
	check(answered,"a request that arrives while the server is busy is answered");
	if(slow>=0)close(slow);
	if(control>=0)close(control);
	local_alias("127.0.0.2",false);
}

static void test_security_defaults(int bus){
	check(config_missing_auth(bus),"publish a route without authentication");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /badpublic/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
		false,&response_a)==0&&response_a.status==404,
		"route without explicit authentication is rejected");
	check(config_with_extra(bus,false),"restore explicit route authentication");
	check(wait_listener(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,true,5000),
		"restored routes reopen the test listener");
	check(config_default_listener(bus),"publish configuration without listeners");
	check(wait_listener("127.0.0.1","8080",true,5000),
		"unconfigured listener defaults to loopback");
	if(!access("/usr/lib/script/libtcc1.a",R_OK)){
		bool ok=request_endpoint(HTTPD_TEST_IPV4,"8080",
			"GET /uid HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
			&response_a)==0&&response_a.status==200&&response_a.body&&
			!strcmp((char*)response_a.body,"unprivileged");
		if(!ok)dump_response("script worker identity",&response_a);
		check(ok,"script workers default to an unprivileged identity");
		bool closed=request_endpoint(HTTPD_TEST_IPV4,"8080",
			"GET /fds HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
			&response_a)==0&&response_a.status==200&&response_a.body&&
			!strcmp((char*)response_a.body,"closed");
		if(!closed)dump_response("script worker fds",&response_a);
		check(closed,"script workers close inherited descriptors above the soft limit");
		bool isolated=request_endpoint(HTTPD_TEST_IPV4,"8080",
			"GET /isolate HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
			&response_a)==0&&response_a.status==200&&response_a.body&&
			!strcmp((char*)response_a.body,"clean");
		if(!isolated)dump_response("script worker isolation",&response_a);
		check(isolated,"script workers do not inherit inline config secrets");
	}else skip("script worker uid needs the TinyCC runtime");
	check(config_with_extra(bus,false),"restore test listeners");
}

static size_t paced_large_transfer(bool*head){
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	if(fd>=0){
		int flags=fcntl(fd,F_GETFL);
		if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0){close(fd);fd=-1;}
	}
	static const char request[]=
		"GET /static/large.bin HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	bool sent=fd>=0&&send_all(fd,request,sizeof(request)-1);
	exchange_reader=(test_reader){.fd=fd};
	*head=sent&&read_response(&exchange_reader,true,&response_a)==0&&response_a.status==200;
	const char*length=*head?response_header(&response_a,"Content-Length"):NULL;
	size_t remaining=length?strtoull(length,NULL,10):0,received=0;
	unsigned char*buffer=malloc(32768);
	uint64_t started=now_ms();
	while(remaining&&buffer){
		size_t take=remaining<32768U?remaining:32768U;
		if(reader_exact(&exchange_reader,buffer,take)<0){
			int error=errno;
			printf("httpd selftest: transfer stopped after %zu bytes in %llu ms: %s\n",
				received,(unsigned long long)(now_ms()-started),strerror(error));
			break;
		}
		remaining-=take;received+=take;usleep(20000);
	}
	free(buffer);
	if(fd>=0)close(fd);
	return received;
}

static void test_write_progress(int bus){
	bool head=false;
	check(config_write_timeout(bus,2000,15000),"publish response write deadlines");
	size_t received=paced_large_transfer(&head);
	if(!(head&&received==4*1024*1024))
		printf("httpd selftest: write progress: head %d received %zu\n",head,received);
	check(head&&received==4*1024*1024,
		"write progress refreshes the per-write deadline");
	check(config_write_timeout(bus,2000,1000),"publish a short total response deadline");
	received=paced_large_transfer(&head);
	check(head&&received&&received<4*1024*1024,
		"the absolute response deadline stops a progressing transfer");
	check(config_with_extra(bus,false),"restore response write deadlines");
}

static size_t blocked_script_body_size(void){
	enum{LIMIT=512*1024};
	int sockets[2]={-1,-1};
	char*data=calloc(1,LIMIT);
	size_t used=0;
	bool full=false;
	if(!data||socketpair(AF_UNIX,SOCK_STREAM,0,sockets)<0)goto done;
	while(used<LIMIT){
		ssize_t sent=send(sockets[0],data,LIMIT-used,MSG_DONTWAIT|MSG_NOSIGNAL);
		if(sent>0){used+=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		full=sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK);
		break;
	}
done:
	if(sockets[0]>=0)close(sockets[0]);
	if(sockets[1]>=0)close(sockets[1]);
	free(data);
	return full&&used<LIMIT?used+1:0;
}

static void test_script_write_deadline(int bus){
	size_t body=blocked_script_body_size();
	char file[128],header[256];
	int master=-1,slave=-1;
	if(!body){check(false,"measure the blocked worker socket capacity");return;}
	bool pty=openpty(&master,&slave,file,NULL,NULL)==0;
	if(!pty)printf("httpd selftest: blocked script pty: %s\n",strerror(errno));
	int header_length=snprintf(header,sizeof(header),
		"GET /fifo HTTP/1.1\r\nHost: test\r\nContent-Length: %zu\r\n"
		"Connection: close\r\n\r\n",body);
	char*request=header_length>0?malloc((size_t)header_length+body+1):NULL;
	if(!pty||!request){
		check(false,"a blocked script worker write obeys the request deadline");
		if(master>=0)close(master);
		if(slave>=0)close(slave);
		free(request);
		return;
	}
	memcpy(request,header,(size_t)header_length);
	memset(request+header_length,'x',body);request[header_length+body]=0;
	check(config_blocked_script(bus,file),"publish a script route whose worker blocks");
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	bool sent=fd>=0&&send_all(fd,request,(size_t)header_length+body);
	exchange_reader=(test_reader){.fd=fd};
	bool timed_out=sent&&read_response(&exchange_reader,false,&response_a)==0&&
		response_a.status==504;
	check(timed_out,"a blocked script worker write obeys the request deadline");
	if(fd>=0)close(fd);
	free(request);
	close(master);close(slave);
	check(config_with_extra(bus,false),"restore script routes after the deadline test");
}

static void test_auth_throttle(int bus){
	static const char bad_token[]=
		"GET /token HTTP/1.1\r\nHost: test\r\nAuthorization: Bearer wrong\r\n"
		"Connection: close\r\n\r\n";
	static const char good_token[]=
		"GET /token HTTP/1.1\r\nHost: test\r\nAuthorization: Bearer sekret\r\n"
		"Connection: close\r\n\r\n";
	static const char public_route[]=
		"GET /public/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	check(config_with_extra(bus,false),"publish policy for auth throttle tests");
	bool interleaved=true;
	for(unsigned i=0;i<HTTPD_AUTH_FAILURES;i++){
		interleaved=interleaved&&request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			bad_token,false,&response_a)==0&&response_a.status==401;
		interleaved=interleaved&&request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			public_route,false,&response_a)==0&&response_a.status==200;
	}
	check(interleaved&&request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,good_token,false,
		&response_a)==0&&response_a.status==401,
		"public requests do not reset authentication failures");
	check(config_with_extra(bus,false),"reset auth throttle state");
	bool ipv6_failed=true;
	for(unsigned i=0;i<HTTPD_AUTH_FAILURES;i++)
		ipv6_failed=ipv6_failed&&request_endpoint(HTTPD_TEST_IPV6,HTTPD_TEST_PORT6,
			bad_token,false,&response_a)==0&&response_a.status==401;
	bool ipv4_ok=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,good_token,false,
		&response_a)==0&&response_a.status==200;
	check(ipv6_failed&&ipv4_ok&&request_endpoint(HTTPD_TEST_IPV6,HTTPD_TEST_PORT6,
		good_token,false,&response_a)==0&&response_a.status==401,
		"another client's success does not clear a throttled address");
	check(config_with_extra(bus,false),"restore auth throttle state");
}

static void test_auth_budget(int bus){
	static const char missing_creds[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nContent-Length: 0\r\n"
		"Connection: close\r\n\r\n";
	static const char bad_creds[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpiYWQ=\r\n"
		"Content-Length: 0\r\nConnection: close\r\n\r\n";
	static const char good_creds[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpwYXNz\r\n"
		"Content-Length: 0\r\nConnection: close\r\n\r\n";
	static const char good_keepalive[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpwYXNz\r\n"
		"Content-Length: 0\r\n\r\n";
	if(!secret_up){
		skip("verified credentials are cached for a connection");
		skip("many failures from two addresses do not lock out the account");
		return;
	}
	check(conf_secret_set(bus,HTTPD_TEST_SECRET_CACHE,CONF_SECRET_HASH,
		HTTPD_TEST_PASS_HASH,strlen(HTTPD_TEST_PASS_HASH))==0,
		"create a separate secret for auth budget coverage");
	check(config_basic_secret_keepalive(bus,HTTPD_TEST_SECRET_CACHE,5000),
		"publish authentication with the cache-test secret");
	check(wait_status(good_creds,200,10000),
		"the cache-test secret route is ready");
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	bool first=fd>=0&&exchange(fd,good_keepalive,false,&response_a)==0&&response_a.status==200;
	bool rotated=conf_secret_set(bus,HTTPD_TEST_SECRET_CACHE,CONF_SECRET_HASH,
		HTTPD_TEST_ROTATED_HASH,strlen(HTTPD_TEST_ROTATED_HASH))==0;
	bool cached=first&&rotated&&exchange(fd,good_keepalive,false,&response_b)==0&&
		response_b.status==200;
	if(!cached)printf("httpd selftest: cached keepalive first %d second %d\n",
		first,response_b.status);
	check(cached,"verified credentials skip confd for later keep-alive requests");
	if(fd>=0)close(fd);
	check(config_basic_secret(bus),"publish authentication with the account secret");
	check(wait_status(missing_creds,401,10000),
		"the account-secret route is ready");
	bool aliases=local_alias("127.0.0.2",true)&&local_alias("127.0.0.3",true)&&
		local_alias("127.0.0.4",true);
	if(!aliases)printf("httpd selftest: add loopback aliases: %s\n",strerror(errno));
	check(aliases,"add loopback aliases for separate clients");
	static const char*const sources[]={"127.0.0.2","127.0.0.3"};
	bool attempts=true;
	for(size_t i=0;i<sizeof(sources)/sizeof(*sources);i++)
		for(unsigned attempt=0;attempt<HTTPD_AUTH_FAILURES+1U;attempt++){
			bool rejected=request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
				sources[i],bad_creds,false,&response_a)==0&&response_a.status==401;
			if(!rejected)printf("httpd selftest: auth budget %s attempt %u status %d\n",
				sources[i],attempt,response_a.status);
			attempts=attempts&&rejected;
		}
	bool good=request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,"127.0.0.4",
		good_creds,false,&response_a)==0&&response_a.status==200;
	if(!good)printf("httpd selftest: auth budget good status %d\n",response_a.status);
	check(attempts&&good,
		"failures from two addresses do not exhaust the shared confd budget");
	local_alias("127.0.0.4",false);local_alias("127.0.0.3",false);
	local_alias("127.0.0.2",false);
	check(conf_secret_delete(bus,HTTPD_TEST_SECRET_CACHE)==0,
		"remove the cache-test secret");
}

static void test_auth_rotation(int bus){
	static const char good_keepalive[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpwYXNz\r\n"
		"Content-Length: 0\r\n\r\n";
	if(!secret_up){
		skip("rotating a secret invalidates cached HTTP credentials");
		return;
	}
	check(conf_secret_set(bus,HTTPD_TEST_SECRET_CACHE,CONF_SECRET_HASH,
		HTTPD_TEST_PASS_HASH,strlen(HTTPD_TEST_PASS_HASH))==0,
		"create a secret for cache rotation");
	check(config_basic_secret_keepalive(bus,HTTPD_TEST_SECRET_CACHE,10000),
		"publish authentication for cache rotation");
	check(wait_status(good_keepalive,200,10000),"the rotation route is ready");
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	bool first=fd>=0&&exchange(fd,good_keepalive,false,&response_a)==0&&
		response_a.status==200;
	check(conf_secret_set(bus,HTTPD_TEST_SECRET_CACHE,CONF_SECRET_HASH,
		HTTPD_TEST_ROTATED_HASH,strlen(HTTPD_TEST_ROTATED_HASH))==0,
		"rotate the cached secret");
	usleep((HTTPD_AUTH_CACHE_TTL+500)*1000U);
	bool rejected=first&&exchange(fd,good_keepalive,false,&response_b)==0&&
		response_b.status==401;
	if(!rejected)printf("httpd selftest: cached rotation first %d second %d\n",
		first,response_b.status);
	check(rejected,"rotating a secret invalidates cached HTTP credentials");
	if(fd>=0)close(fd);
	check(conf_secret_delete(bus,HTTPD_TEST_SECRET_CACHE)==0,
		"remove the rotated secret");
	check(config_with_extra(bus,false),"restore auth policy after cache rotation");
}

static void test_auth_flood(int bus){
	static const char bad_creds[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpiYWQ=\r\n"
		"Content-Length: 0\r\nConnection: close\r\n\r\n";
	static const char good_creds[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpwYXNz\r\n"
		"Content-Length: 0\r\nConnection: close\r\n\r\n";
	static const char*const sources[]={"127.0.0.2","127.0.0.3","127.0.0.4"};
	enum{FLOOD=64};
	char address[HTTPD_MAX_ADDRESS];
	if(!secret_up){
		skip("many addresses do not lock the account or shared verify budget");
		return;
	}
	check(conf_secret_set(bus,"/users/test/password",CONF_SECRET_PASSWORD,"pass",4)==0&&
		conf_secret_set(bus,"/desktop/lock-pin",CONF_SECRET_PASSWORD,"1234",4)==0,
		"create account and PIN secrets for the flood test");
	check(config_basic_secret(bus),"publish authentication with the account secret");
	check(wait_status("POST /basic HTTP/1.1\r\nHost: test\r\nContent-Length: 0\r\n"
		"Connection: close\r\n\r\n",401,10000),"the account-secret route is ready");
	bool aliases=local_alias("127.0.0.5",true);
	for(size_t i=0;i<sizeof(sources)/sizeof(*sources);i++)
		aliases=aliases&&local_alias(sources[i],true);
	check(aliases,"add loopback aliases for the auth flood");
	bool attempts=true;
	for(size_t i=0;i<sizeof(sources)/sizeof(*sources);i++)
		for(unsigned attempt=0;attempt<HTTPD_AUTH_FAILURES;attempt++){
			bool rejected=request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
				sources[i],bad_creds,false,&response_a)==0&&response_a.status==401;
			attempts=attempts&&rejected;
		}
	bool good=request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,"127.0.0.5",
		good_creds,false,&response_a)==0&&response_a.status==200;
	check(attempts&&good,
		"many addresses do not lock the account or another client");
	for(unsigned i=0;i<FLOOD;i++){
		snprintf(address,sizeof(address),"127.0.0.%u",i+6);
		aliases=aliases&&local_alias(address,true);
		for(unsigned attempt=0;attempt<HTTPD_AUTH_FAILURES;attempt++){
			bool rejected=request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
				address,bad_creds,false,&response_a)==0&&response_a.status==401;
			attempts=attempts&&rejected;
		}
		local_alias(address,false);
	}
	check(config_basic_secret(bus),"reload authentication after the HTTP flood");
	bool recovered=wait_status(good_creds,200,10000);
	if(!recovered)printf("httpd selftest: post-flood authentication %d\n",response_a.status);
	check(recovered,"the HTTP flood does not exhaust the confd path budget");
	bool pin_match=false,sshd_match=false;
	int pin=conf_secret_verify(bus,"/desktop/lock-pin","pin","1234",&pin_match);
	int sshd=conf_secret_verify(bus,"/users/test/password","sshd","pass",&sshd_match);
	if(pin<0||sshd<0)printf("httpd selftest: post-flood verify: pin %s, sshd %s\n",
		pin<0?strerror(errno):"ok",sshd<0?strerror(errno):"ok");
	check(attempts&&aliases&&recovered&&pin==0&&pin_match&&sshd==0&&sshd_match,
		"an HTTP flood leaves sshd and PIN verification available");
	(void)conf_secret_delete(bus,"/desktop/lock-pin");
	(void)conf_secret_delete(bus,"/users/test/password");
	for(size_t i=0;i<sizeof(sources)/sizeof(*sources);i++)
		local_alias(sources[i],false);
	local_alias("127.0.0.5",false);
	check(config_with_extra(bus,false),"restore auth policy after the flood");
	check(wait_status("GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n"
		"Connection: close\r\n\r\n",200,10000),"static routes recover after the auth flood");
	usleep(500000);
}

static void test_auth_table_takeover(int bus){
	static const char no_creds[]=
		"POST /basic HTTP/1.1\r\nHost: test\r\n"
		"Content-Length: 0\r\nConnection: close\r\n\r\n";
	static const char good_creds[]=
		"POST /slot HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpwYXNz\r\n"
		"Content-Length: 0\r\nConnection: close\r\n\r\n";
	char address[HTTPD_MAX_ADDRESS];
	if(!secret_up){
		skip("a new throttle slot does not inherit another address's failures");
		return;
	}
	check(conf_secret_set(bus,HTTPD_TEST_SECRET_CACHE,CONF_SECRET_HASH,
		HTTPD_TEST_PASS_HASH,strlen(HTTPD_TEST_PASS_HASH))==0,
		"create a second secret for the throttle-slot test");
	check(config_basic_secret_slots(bus,HTTPD_TEST_SECRET_CACHE),
		"publish authentication before the slot test");
	check(wait_status("POST /basic HTTP/1.1\r\nHost: test\r\nContent-Length: 0\r\n"
		"Connection: close\r\n\r\n",401,10000),"the slot-test route is ready");
	check(wait_status(good_creds,200,10000),"the throttle-slot target route is ready");
	bool aliases=true;
	for(unsigned i=2;i<2+HTTPD_AUTH_CLIENTS;i++){
		snprintf(address,sizeof(address),"127.0.0.%u",i);
		aliases=aliases&&local_alias(address,true);
	}
	aliases=aliases&&local_alias("127.0.0.34",true);
	check(aliases,"add loopback aliases for the throttle-slot test");
	bool attempts=true;
	for(unsigned attempt=0;attempt<HTTPD_AUTH_FAILURES;attempt++)
		attempts=attempts&&request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			"127.0.0.2",no_creds,false,&response_a)==0&&response_a.status==401;
	for(unsigned i=3;i<2+HTTPD_AUTH_CLIENTS;i++){
		snprintf(address,sizeof(address),"127.0.0.%u",i);
		attempts=attempts&&request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			address,no_creds,false,&response_a)==0&&response_a.status==401;
	}
	bool good=request_endpoint_from(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,"127.0.0.34",
		good_creds,false,&response_a)==0&&response_a.status==200;
	check(attempts&&good,
		"a new throttle slot does not inherit another address's failures");
	for(unsigned i=2;i<2+HTTPD_AUTH_CLIENTS;i++){
		snprintf(address,sizeof(address),"127.0.0.%u",i);
		local_alias(address,false);
	}
	local_alias("127.0.0.34",false);
	check(conf_secret_delete(bus,HTTPD_TEST_SECRET_CACHE)==0,
		"remove the throttle-slot secret");
	check(config_with_extra(bus,false),"restore auth policy after the slot test");
}

static void test_empty_secret(int bus){
	static const char request[]=
		"GET /empty-secret HTTP/1.1\r\nHost: test\r\nX-Auth-Token:\r\n"
		"Connection: close\r\n\r\n";
	if(!secret_up){
		skip("empty token secrets are rejected");
		return;
	}
	check(conf_secret_set(bus,HTTPD_TEST_SECRET_EMPTY,CONF_SECRET_OPAQUE,NULL,0)==0,
		"create an empty token secret");
	check(config_token_secret_path(bus,HTTPD_TEST_SECRET_EMPTY),
		"publish a token route with an empty secret");
	check(wait_status(request,401,10000),"empty token secrets are rejected");
	check(conf_secret_delete(bus,HTTPD_TEST_SECRET_EMPTY)==0,
		"remove the empty token secret");
	check(config_with_extra(bus,false),"restore unauthenticated policy");
}

static void test_auth_inheritance(int bus){
	static const char *static_auth=
		"GET /inherit/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	static const char *static_creds=
		"GET /inherit/sample.txt HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\nConnection: close\r\n\r\n";
	static const char *public_route=
		"GET /public/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	static const char *badcfg=
		"GET /badcfg/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	static const char *secretcfg=
		"GET /secretcfg/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	check(config_auth(bus,0),"publish inherited authentication policy");
	check(wait_status(static_auth,401,10000),"omitted route auth inherits global auth");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,public_route,false,&response_a)==0&&
		response_a.status==200,"route auth none explicitly opts out");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,static_creds,false,&response_a)==0&&
		response_a.status==200,"inherited auth accepts configured credentials");
	check(config_auth(bus,1),"publish config with boolean auth opt-out");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,badcfg,false,&response_a)==0&&
		response_a.status==404&&wait_status(static_auth,401,1000),
		"boolean auth disable is rejected without replacing policy");
	check(config_auth(bus,2),"publish config with missing auth secret");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,badcfg,false,&response_a)==0&&
		response_a.status==404&&wait_status(static_auth,401,1000),
		"enabled auth without credentials is rejected");
	check(config_auth(bus,3),"publish token authentication with confd secret");
	check(wait_status(secretcfg,200,10000),
		"token authentication accepts a confd secret path");
	check(config_root_string(bus),"publish string root with inherited authentication");
	check(wait_status("GET " HTTPD_TEST_ROOT "/www/sample.txt HTTP/1.1\r\nHost: test\r\n"
		"Connection: close\r\n\r\n",401,10000),
		"string root route inherits top-level authentication");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET " HTTPD_TEST_ROOT "/www/sample.txt HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic Z3Vlc3Q6Z3Vlc3Q=\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==200,
		"string root route accepts inherited credentials");
	if(secret_up){
		check(config_basic_secret(bus),"publish basic authentication with a confd secret");
		static const char *secret_ok=
			"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpwYXNz\r\n"
			"Content-Length: 0\r\nConnection: close\r\n\r\n";
		check(wait_status(secret_ok,200,10000),
			"basic authentication passes a terminated confd password");
		static const char *secret_bad=
			"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpiYWQ=\r\n"
			"Content-Length: 0\r\nConnection: close\r\n\r\n";
		static const char *secret_nul=
			"POST /basic HTTP/1.1\r\nHost: test\r\n"
			"Authorization: Basic dTpwYXNzAGp1bms=\r\n"
			"Content-Length: 0\r\nConnection: close\r\n\r\n";
		bool limited=true;
		for(unsigned i=0;i<HTTPD_AUTH_FAILURES;i++)
			limited=limited&&request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,secret_bad,false,
				&response_a)==0&&response_a.status==401;
		check(request_endpoint(HTTPD_TEST_IPV6,HTTPD_TEST_PORT6,secret_nul,false,
			&response_a)==0&&response_a.status==401,
			"basic authentication rejects embedded NUL bytes");
		check(limited,"repeated basic failures are rejected");
		check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,secret_ok,false,
			&response_a)==0&&response_a.status==401,
			"failed client is rate limited before confd account lockout");
		check(request_endpoint(HTTPD_TEST_IPV6,HTTPD_TEST_PORT6,secret_ok,false,
			&response_a)==0&&response_a.status==200,
			"another client can still authenticate while one client is limited");
	}else{
		skip("basic authentication with a confd secret");
		skip("basic authentication rejects embedded NUL bytes");
		skip("repeated basic failures are rejected");
		skip("failed client is rate limited before confd account lockout");
		skip("another client can still authenticate while one client is limited");
	}
	check(config_basic_padding(bus),"publish basic credentials needing two pad bytes");
	check(wait_status("POST /basic HTTP/1.1\r\nHost: test\r\n"
		"Authorization: Basic dXM6cA==\r\nContent-Length: 0\r\n"
		"Connection: close\r\n\r\n",200,10000),
		"base64 credentials accept standard double padding");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dTpwYXNz\r\n"
		"Content-Length: 0\r\nConnection: close\r\n\r\n",false,&response_a)==0&&
		response_a.status==401,"basic authentication rejects a shorter user name");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"POST /basic HTTP/1.1\r\nHost: test\r\nAuthorization: Basic dXVzOnA=\r\n"
		"Content-Length: 0\r\nConnection: close\r\n\r\n",false,&response_a)==0&&
		response_a.status==401,"basic authentication rejects a longer user name");
	check(config_with_extra(bus,false),"restore unauthenticated policy");
	check(wait_status("GET /static/sample.txt HTTP/1.1\r\nHost: test\r\n"
		"Connection: close\r\n\r\n",200,10000),
		"restored policy removes inherited auth");
}

static bool child_request(const char*request){
	int fd=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
	if(fd<0)return false;
	bool ok=exchange(fd,request,false,&response_a)==0&&response_a.status==200;
	close(fd);
	return ok;
}

static void test_concurrency(void){
	enum{CLIENTS=8};
	pid_t children[CLIENTS];
	for(int i=0;i<CLIENTS;i++)children[i]=-1;
	for(int i=0;i<CLIENTS;i++){
		children[i]=fork();
		if(!children[i]){
			errno=0;
			bool ok=child_request(
				"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n");
			if(!ok){printf("httpd selftest: client %d: status %d errno %d\n",
				i,response_a.status,errno);fflush(stdout);}
			_exit(ok?0:1);
		}
	}
	bool ok=true;
	for(int i=0;i<CLIENTS;i++){
		int status=0;
		if(children[i]<=0||waitpid(children[i],&status,0)!=children[i]||
			!WIFEXITED(status)||WEXITSTATUS(status))ok=false;
	}
	check(ok,"concurrent clients complete without interference");
}

static void test_log_query(int bus){
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /static/sample.txt?" HTTPD_TEST_LOG_QUERY " HTTP/1.1\r\nHost: test\r\n"
		"Connection: close\r\n\r\n",false,&response_a)==0&&response_a.status==200,
		"query-string probe succeeds");
	log_probe_seen=log_query_leak=false;
	test_wait_while(!log_probe_seen){
		aux_log_query query={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="httpd"};
		uint64_t lost=0;
		(void)aux_log_read(bus,&query,count_httpd_log,NULL,&lost);
		if(!log_probe_seen)usleep(100000);
	}
	check(log_probe_seen&&!log_query_leak,
		"access logs contain the path without the query string");
}

static bool failed_listen_transaction(int bus,const char*first,const char*second,
	const char*host,const char*transient_port,const char*old_host,
	const char*old_port){
	static const char request[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	ipcbus_value*root=config_with_listeners(first,second,false,2,0);
	if(!root||!map_bool(root,"selftest_listen_observe",true)||
		!config_publish_async(bus,root))return false;
	bool barrier=wait_listener_started(config_generation,0);
	int transient=barrier?connect_endpoint(host,transient_port):-1;
	bool sent=transient>=0&&send_all(transient,request,sizeof(request)-1U);
	unsigned char release=1;
	if(barrier&&config_control>=0)(void)write(config_control,&release,sizeof(release));
	bool applied=config_applied(bus,config_generation);
	bool rejected=applied&&!reload_accepted&&reload_error==EADDRINUSE;
	bool reset=sent&&peer_closed_without_response(transient,3000U);
	if(transient>=0)close(transient);
	bool old_service=request_endpoint(old_host,old_port,
		request,false,&response_a)==0&&response_a.status==200;
	if(!barrier||!sent||!rejected||!reset||!old_service)
		printf("httpd selftest: listen rollback barrier %d sent %d applied %d accepted %d error %llu reset %d old %d\n",
			barrier,sent,applied,reload_accepted,(unsigned long long)reload_error,reset,old_service);
	return barrier&&rejected&&reset&&old_service;
}

static bool listener_reload_probe(int bus,const char*first,const char*second,
	const char*host,const char*port){
	static const char request[]=
		"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n";
	uint64_t previous=apply_generation;
	ipcbus_value*config=config_with_listeners(first,second,false,0,0);
	bool accepted=config&&config_publish(bus,config)&&reload_accepted&&
		reload_error==0&&reload_generation>previous;
	bool listening=accepted&&wait_listener_bounded(host,port,true,5000U);
	bool served=listening&&request_endpoint(host,port,request,false,&response_a)==0&&
		response_a.status==200;
	if(!served)printf("httpd selftest: overlapping listener reload accepted %d error %d generation %llu/%llu port %s response %d\n",
		accepted,reload_error,(unsigned long long)reload_generation,
		(unsigned long long)previous,port,response_a.status);
	return served;
}

static void test_overlapping_listener_rollback(int bus){
	ipcbus_value*config=config_with_listeners("0.0.0.0:18084",NULL,false,1,0);
	uint64_t previous=apply_generation;
	bool published=config&&config_publish(bus,config);
	bool rejected=published&&reload_generation>previous&&!reload_accepted&&
		reload_error==EADDRINUSE&&reload_listener_binds==1U&&
		reload_listener_starts==0U;
	bool old_listener=wait_listener_bounded(HTTPD_TEST_IPV4,"18084",true,1000U)&&
		request_endpoint(HTTPD_TEST_IPV4,"18084",
			"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
			false,&response_a)==0&&response_a.status==200;
	bool no_new_listener=wait_listener_bounded("127.0.0.2","18084",false,1000U);
	if(!rejected||!old_listener||!no_new_listener)
		printf("httpd selftest: overlap rollback published %d accepted %d errno %d bound %u started %u old %d new_down %d\n",
			published,reload_accepted,reload_error,reload_listener_binds,
			reload_listener_starts,old_listener,no_new_listener);
	check(rejected&&old_listener&&no_new_listener,
		"a failed overlapping replacement restores the old listener");
}

static void test_listener_restore_retry(int bus){
	apply_result previous_status={0};
	uint64_t previous=read_apply_result(bus,&previous_status)?
		previous_status.generation:apply_generation;
	ipcbus_value*specific=config_with_listeners("127.0.0.1:18087",NULL,false,0,0);
	bool setup_published=specific&&config_publish_async(bus,specific);
	bool setup_applied=setup_published&&config_property_advanced(bus,previous);
	bool listening=setup_applied&&wait_listener_bounded(HTTPD_TEST_IPV4,"18087",true,5000U);
	bool prepared=listening&&reload_accepted&&!reload_degraded&&reload_error==0;
	if(!prepared)printf("httpd selftest: restore retry setup published %d applied %d accepted %d degraded %d errno %d generation %llu/%llu listening %d\n",
		setup_published,setup_applied,reload_accepted,reload_degraded,reload_error,
		(unsigned long long)reload_generation,(unsigned long long)apply_generation,
		listening);
	check(prepared,"prepare a listener for restore-failure retry");
	if(!prepared)return;
	previous=apply_generation;
	ipcbus_value*wildcard=config_with_listeners("0.0.0.0:18087",NULL,false,1,1);
	bool published=wildcard&&config_publish_async(bus,wildcard);
	bool degraded=published&&config_property_advanced(bus,previous)&&
		!reload_accepted&&reload_degraded&&reload_error==EADDRINUSE;
	check(degraded,"a failed listener restore reports degraded service");
	bool unavailable=degraded&&
		!wait_listener_bounded(HTTPD_TEST_IPV4,"18087",true,100U);
	previous=apply_generation;
	ipcbus_value*route=config_with_listener_route("127.0.0.1:18087");
	bool route_published=route&&config_publish_async(bus,route);
	unsigned char release=1;
	if(config_control>=0)(void)write(config_control,&release,sizeof(release));
	bool retried=route_published&&config_property_advanced(bus,previous)&&
		reload_accepted&&
		!reload_degraded&&reload_error==0&&
		wait_listener_bounded(HTTPD_TEST_IPV4,"18087",true,5000U)&&
		request_endpoint(HTTPD_TEST_IPV4,"18087",
			"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
			false,&response_a)==0&&response_a.status==200;
	check(unavailable&&retried,
		"a route-only apply retries and restores a degraded listener");
	previous=apply_generation;
	bool restore_published=config_publish_async(bus,config_value(false));
	bool restored=restore_published&&config_property_advanced(bus,previous)&&reload_accepted&&
		!reload_degraded&&reload_error==0;
	check(restored,
		"restore listeners after the degraded retry test");
}

static void test_overlapping_listener_reload(int bus){
	bool alias=local_alias("127.0.0.2",true);
	check(alias,"prepare a second loopback address for listener address-set changes");
	bool grew=alias&&listener_reload_probe(bus,"127.0.0.1:18086",NULL,
		HTTPD_TEST_IPV4,"18086");
	bool added=grew&&listener_reload_probe(bus,"127.0.0.1:18086",
		"127.0.0.2:18086","127.0.0.2","18086");
	check(added,"adding an address on an existing listener port is accepted");
	bool removed=added&&listener_reload_probe(bus,"127.0.0.1:18086",NULL,
		HTTPD_TEST_IPV4,"18086");
	bool removed_address_down=removed&&wait_listener_bounded("127.0.0.2","18086",false,1000U);
	check(removed&&removed_address_down,
		"removing an address on an existing listener port is accepted");
	bool specific=listener_reload_probe(bus,"127.0.0.1:18084",NULL,
		HTTPD_TEST_IPV4,"18084");
	test_overlapping_listener_rollback(bus);
	bool wildcard=specific&&listener_reload_probe(bus,"0.0.0.0:18084",NULL,
		HTTPD_TEST_IPV4,"18084")&&
		request_endpoint("127.0.0.2","18084",
			"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
			false,&response_a)==0&&response_a.status==200;
	check(wildcard,"replacing a specific listener with a wildcard on its port is accepted");
	bool any=listener_reload_probe(bus,"0.0.0.0:18085",NULL,
		HTTPD_TEST_IPV4,"18085");
	bool narrowed=any&&listener_reload_probe(bus,"127.0.0.1:18085",NULL,
		HTTPD_TEST_IPV4,"18085")&&
		wait_listener_bounded("127.0.0.2","18085",false,1000U);
	check(narrowed,"replacing a wildcard listener with a specific address is accepted");
	local_alias("127.0.0.2",false);
	check(config_with_extra(bus,true),"restore the default listeners after overlap tests");
}

static void test_log_and_reload(int bus){
	aux_log_query query={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="httpd"};
	uint64_t lost=0;
	(void)aux_log_read(bus,&query,count_httpd_log,NULL,&lost);
	check(log_records>0,"access records reach logd");
	check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
		"GET /live HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
		&response_a)==0&&response_a.status==404,"new route is absent before reload");
	check(config_with_extra(bus,true),"publish reloaded confd configuration");
	bool live=false;
	test_wait_while(!live){
		live=request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
			"GET /live HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
			&response_a)==0&&response_a.status==200;
		if(!live)usleep(100000);
	}
	check(live,"confd change enables the new route without restart");
	uint64_t prior_apply=apply_generation;
	bool deleted=conf_delete(bus,CONF_NAMESPACE_SYSTEM,HTTPD_CONFIG_PATH)==0&&
		config_property_advanced(bus,prior_apply)&&reload_accepted&&reload_error==0;
	check(deleted,"remove httpd configuration and observe its accepted generation");
	check(wait_listener(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,false,5000),
		"empty configuration closes every listener");
	check(config_with_extra(bus,true),"restore httpd configuration");
	check(wait_listener(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,true,5000),
		"restored configuration opens listeners again");
	ipcbus_value*overlap=config_with_listeners(
		HTTPD_TEST_IPV4 ":18084",HTTPD_TEST_IPV4 ":18084",true,0,0);
	prior_apply=apply_generation;
	bool same_published=overlap&&config_publish(bus,overlap);
	int same_error=errno;
	bool same=same_published&&!reload_accepted&&
		reload_error==EADDRINUSE&&reload_generation>prior_apply&&
		!reload_listener_binds&&!reload_listener_starts;
	if(!same)printf("httpd selftest: duplicate listener published %d publish_errno %d accepted %d errno %d binds %u starts %u generation %llu/%llu\n",
		same_published,same_error,
		reload_accepted,reload_error,reload_listener_binds,reload_listener_starts,
		(unsigned long long)reload_generation,(unsigned long long)apply_generation);
	overlap=config_with_listeners("0.0.0.0:18084",HTTPD_TEST_IPV4 ":18084",true,0,0);
	prior_apply=apply_generation;
	bool wildcard_published=overlap&&config_publish(bus,overlap);
	int wildcard_error=errno;
	bool wildcard=wildcard_published&&!reload_accepted&&
		reload_error==EADDRINUSE&&reload_generation>prior_apply&&
		!reload_listener_binds&&!reload_listener_starts;
	if(!same||!wildcard)
		printf("httpd selftest: listener conflicts duplicate %d wildcard %d publish_errno %d accepted %d errno %d binds %u starts %u\n",
			same,wildcard,wildcard_error,reload_accepted,reload_error,
			reload_listener_binds,reload_listener_starts);
	check(same&&wildcard,
		"duplicate and wildcard-overlapping listeners fail before listen");
	int busy=busy_listener();
	check(busy>=0,"reserve a port for the failing reload");
	if(busy>=0){
		ipcbus_value*conflicting=config_with_busy_listener();
		check(conflicting!=NULL,"build a configuration with a busy listener");
		if(conflicting){
			prior_apply=apply_generation;
			check(config_publish(bus,conflicting),"publish a conflicting httpd configuration");
			check(reload_generation>prior_apply&&!reload_accepted,
				"a failed bind reports the reload as rejected");
			check(reload_error==EADDRINUSE,
				"a failed bind reports EADDRINUSE through the apply property");
			response_clear(&response_a);
			check(request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
				"GET /live HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
				&response_a)==0&&response_a.status==200,
				"the old listener keeps serving after a failed reload");
			int half_open=connect_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PROBE_PORT);
			if(half_open>=0)close(half_open);
			bool transient_rollback=failed_listen_transaction(bus,
				"127.0.0.1:18084","127.0.0.1:18085",HTTPD_TEST_IPV4,
				"18084",HTTPD_TEST_IPV4,HTTPD_TEST_PORT);
			bool transient_rollback6=failed_listen_transaction(bus,
				"[::1]:18088","[::1]:18089",HTTPD_TEST_IPV6,
				"18088",HTTPD_TEST_IPV6,HTTPD_TEST_PORT6);
			check(half_open<0&&transient_rollback&&transient_rollback6,
				"rollback never serves a transient IPv4 or IPv6 listener and preserves old service");
			prior_apply=apply_generation;
			ipcbus_value*replacement=config_with_listeners("127.0.0.1:18086",NULL,false,0,0);
			bool accepted=replacement&&config_publish(bus,replacement)&&reload_accepted&&
				reload_error==0&&reload_generation>prior_apply;
	bool replaced=accepted&&wait_listener_bounded(HTTPD_TEST_IPV4,"18086",true,5000U)&&
				request_endpoint(HTTPD_TEST_IPV4,"18086",
					"GET /static/sample.txt HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",
					false,&response_a)==0&&response_a.status==200&&
				wait_listener_bounded(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,false,5000U);
			if(!replaced)printf("httpd selftest: replacement accepted %d error %d generation %llu/%llu listener %d response %d\n",
				accepted,reload_error,(unsigned long long)reload_generation,
				(unsigned long long)config_generation,
				wait_listener_bounded(HTTPD_TEST_IPV4,"18086",true,100U),response_a.status);
			check(replaced,"an accepted generation replaces the listener endpoint");
			prior_apply=apply_generation;
			bool restored=config_with_extra(bus,true)&&reload_accepted&&reload_error==0&&
				reload_generation>prior_apply&&
				wait_listener_bounded(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,true,5000U)&&
				request_endpoint(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,
					"GET /live HTTP/1.1\r\nHost: test\r\nConnection: close\r\n\r\n",false,
					&response_a)==0&&response_a.status==200;
			check(restored,"a later accepted generation restores the original endpoint");
			test_overlapping_listener_reload(bus);
		}
		close(busy);
	}
}

static bool run_capture(char*const argv[],const char*path,const char*expected){
	pid_t child=spawn_program(argv);
	int status=0;
	if(child<=0||waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))return false;
	char text[1024];
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	ssize_t got=fd>=0?read(fd,text,sizeof(text)-1):-1;
	if(fd>=0)close(fd);
	if(got<0)return false;
	text[got]=0;
	return strstr(text,expected)!=NULL;
}

static void test_client_tools(void){
	char*const wget[]={"/bin/wget","-q","-O","/tmp/httpd-wget.out",
		"http://" HTTPD_TEST_IPV4 ":" HTTPD_TEST_PORT "/static/sample.txt",NULL};
	check(run_capture(wget,"/tmp/httpd-wget.out","Static file"),
		"guest wget retrieves a static file");
	if(!access("/usr/bin/busybox",X_OK)){
		char*const busybox[]={"/usr/bin/busybox","wget","-q","-O","/tmp/httpd-busybox.out",
			"http://" HTTPD_TEST_IPV4 ":" HTTPD_TEST_PORT "/static/sample.txt",NULL};
		bool ok=run_capture(busybox,"/tmp/httpd-busybox.out","Static file");
		if(!ok){
			char text[512];
			int fd=open("/tmp/httpd-busybox.out",O_RDONLY|O_CLOEXEC);
			ssize_t got=fd>=0?read(fd,text,sizeof(text)-1):-1;
			if(fd>=0)close(fd);
			if(got<0)got=0;
			text[got]=0;
			printf("httpd selftest: busybox wget output: %s\n",text);
		}
		check(ok,"busybox wget retrieves a static file");
	}
	if(!access("/usr/bin/curl",X_OK)){
		char*const curl[]={"/usr/bin/curl","-fsS","-o","/tmp/httpd-curl.out",
			"http://" HTTPD_TEST_IPV4 ":" HTTPD_TEST_PORT "/static/sample.txt",NULL};
		check(run_capture(curl,"/tmp/httpd-curl.out","Static file"),
			"curl retrieves a static file");
	}
}

int main(int argc,char**argv){
	if(argc==4&&!strcmp(argv[1],"--server")){
		config_notify=atoi(argv[2]);
		config_control=atoi(argv[3]);
		char*arguments[]={"httpd",NULL};
		return httpd_main(1,arguments);
	}
	signal(SIGPIPE,SIG_IGN);
	int bus=ipcbus_create(),status=0;
	pid_t confd=-1,logd=-1,httpd=-1;
	int startup_fd=-1;
	uint64_t prior_apply;
	if(bus<0){printf("httpd selftest: cannot create bus: %s\n",strerror(errno));return 1;}
	ipcbus_set_timeout(bus,TEST_WAIT_MS);
	check(fixture_files(),"write static and script fixtures");
	confd=start_confd(bus);
	check(confd>0&&confd_up,"confd starts for configuration tests");
	logd=start_logd(bus);
	check(logd>0&&logd_up,"logd starts for access log tests");
	if(confd_up&&logd_up){
		unlink(HTTPD_TEST_SECRET ".db");
		unlink(HTTPD_TEST_SECRET ".key");
		secret_up=make_test_secret(bus);
		check(secret_up,"create a confd password secret");
		ipcbus_value*example=NULL;
		check(conf_load(bus,CONF_NAMESPACE_SYSTEM,"/kifs/etc/confd/httpd.yaml","yaml",false)==0&&
			conf_get(bus,CONF_NAMESPACE_SYSTEM,HTTPD_CONFIG_PATH "/listen",&example)==0,"shipped confd example parses");
		size_t listen_count=example?ipcbus_value_count(example):0;
		const char*listen=listen_count?ipcbus_value_as_string(ipcbus_value_at(example,0),NULL):NULL;
		check(listen&&!strcmp(listen,"127.0.0.1:8080"),
			"shipped listeners default to loopback");
		ipcbus_value_free(example);example=NULL;
		int exported=conf_export(bus,CONF_NAMESPACE_SYSTEM,HTTPD_CONFIG_PATH,"json",&example);
		const char*text=exported==0?ipcbus_value_as_string(example,NULL):NULL;
		check(text&&!strstr(text,"\"password\":")&&!strstr(text,"\"token\":"),
			"shipped example contains no literal credentials");
		ipcbus_value_free(example);
	prior_apply=apply_generation;
	bool cleared=conf_delete(bus,CONF_NAMESPACE_SYSTEM,HTTPD_CONFIG_PATH)==0&&
		(!httpd_running||config_property_advanced(bus,prior_apply));
	check(cleared,"clear the shipped example");
		check(conf_set(bus,CONF_NAMESPACE_SYSTEM,"/network/secret",ipcbus_value_string("allowed-value"))==0,
			"publish a value behind a declared script permission");
		bool configured=config_with_extra(bus,false);
		int config_error=errno;
		check(configured,"publish initial httpd configuration");
		check(config_rejects_privileged_route(bus),
			"routes with root or out-of-range identities are rejected");
		if(!configured)printf("httpd selftest: configuration error: %s\n",strerror(config_error));
		bool startup_failure=test_startup_failure(bus);
		bool restored=config_with_extra(bus,false);
		check(startup_failure&&restored,
			"valid configuration can start after a rejected initial load");
		setenv("HTTPD_TEST_INHERITED_MARKER",HTTPD_TEST_INHERITED_MARKER,1);
		char*const help[]={"/bin/httpd","--help",NULL};
		check(run_quiet(help),"httpd applet executes");
		test_secure_worker();
		httpd=spawn_httpd(&startup_fd);
		char startup_line[32]={0};
		bool startup_ok=startup_read_line(startup_fd,startup_line,sizeof(startup_line),10000U)&&
			!strcmp(startup_line,"OK\n");
		if(startup_fd>=0)close(startup_fd);
		httpd_running=httpd>0&&startup_ok;
		bool initial_result=httpd_running&&config_applied(bus,config_generation)&&
			reload_accepted&&!reload_error&&apply_generation==1U;
		if(!startup_ok||!initial_result)printf("httpd selftest: startup apply line '%s' running %d accepted %d errno %d generation %llu config %llu\n",
			startup_line,httpd_running,reload_accepted,reload_error,
			(unsigned long long)apply_generation,(unsigned long long)config_generation);
		check(startup_ok&&initial_result,
			"startup readiness follows the accepted initial apply result");
		if(httpd>0){
			int status=0;
			if(waitpid(httpd,&status,WNOHANG)==httpd){
				printf("httpd selftest: httpd exited: %s %d\n",
					WIFEXITED(status)?"status":"signal",
					WIFEXITED(status)?WEXITSTATUS(status):WTERMSIG(status));
				httpd=-1;
			}
		}
		bool listening=httpd>0&&wait_listener(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,true,10000);
		check(listening,"httpd listens after loading confd configuration");
		if(!listening){
			aux_log_query query={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="httpd"};
			uint64_t lost=0;
			(void)aux_log_read(bus,&query,print_httpd_log,NULL,&lost);
		}
		if(wait_listener(HTTPD_TEST_IPV4,HTTPD_TEST_PORT,true,1000)){
			test_listener_restore_retry(bus);
			check(httpd_test_write_deadline_retry(),
				"an expired write gets one final nonblocking progress attempt");
			test_log_query(bus);
			test_static_and_range();
#ifdef CONFIG_FUSE_FS
			test_static_short_read();
#endif
			test_keepalive_and_scripts();
			test_pipelining();
			test_slowloris();
			test_bad_requests();
			test_early_error_connections();
			test_body_preflight(bus);
			test_connection_limits(bus);
			test_accept_exhaustion();
			test_accept_burst(bus,httpd);
			test_pending_request_while_busy();
			check(test_fresh_request_while_busy(bus),
				"a fresh connection is answered when it arrives during a running script");
			test_security_defaults(bus);
			test_write_progress(bus);
			test_script_write_deadline(bus);
			test_script_timeout_close(bus,httpd);
			test_script_timeout_large(bus,httpd);
			test_limits_and_permissions();
			test_auth_throttle(bus);
			test_auth_budget(bus);
			test_auth_rotation(bus);
			test_empty_secret(bus);
			test_auth_inheritance(bus);
			test_auth_table_takeover(bus);
			test_auth_flood(bus);
			test_concurrency();
			test_log_and_reload(bus);
			test_client_tools();
		}
	}
	if(httpd>0)stop_program(httpd);
	if(config_ack>=0)close(config_ack);
	if(config_control>=0)close(config_control);
	status=failed?1:0;
	if(failed&&bus>=0){
		aux_log_query query={.level=AUX_LOG_VERBOSE,.pid=-1,.tag="httpd"};
		uint64_t lost=0;
		(void)aux_log_read(bus,&query,print_httpd_log,NULL,&lost);
	}
	if(logd>0)stop_program(logd);
	if(confd>0)stop_program(confd);
	ipcbus_destroy(bus);
	printf("httpd selftest: %u passed, %u failed, %u skipped\n",passed,failed,skipped);
	return status;
}
