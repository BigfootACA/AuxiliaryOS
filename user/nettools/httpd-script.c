/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"httpd.h"
#include"../script/script.h"
#include<conf.h>
#include<sys/prctl.h>

#define HTTPD_SCRIPT_SOURCE_MAX (16U*1024U*1024U)
#define HTTPD_SCRIPT_HEADERS 32U
#define HTTPD_SCRIPT_FRAME_MAX (64U*1024U)

typedef struct script_context{
	ipcbus_value*request;
	ipcbus_value*response;
	const httpd_route*route;
	uint64_t deadline;
}script_context;

static bool script_text_value(const ipcbus_value*value,const char**text,size_t*length){
	size_t size;
	const char*string;
	if(!value||!(string=ipcbus_value_as_string(value,&size)))return false;
	if(memchr(string,0,size))return false;
	if(text)*text=string;
	if(length)*length=size;
	return true;
}

static uint64_t script_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static bool permission_allows(const httpd_route*route,const char*path){
	if(!path||path[0]!='/')return false;
	for(size_t i=0;i<route->permission_count;i++){
		size_t length=strlen(route->permissions[i]);
		if(!strncmp(path,route->permissions[i],length)&&
			(path[length]==0||path[length]=='/'||route->permissions[i][length-1]=='/'))return true;
	}
	return false;
}

static int api_request(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	(void)args;(void)count;
	result->value=script_tree_clone(context->request);
	return result->value?0:-1;
}

static int api_response(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const ipcbus_value*status,*headers,*body;
	int64_t code=200;
	(void)count;(void)result;
	if(context->response){errno=EALREADY;return -1;}
	if(ipcbus_value_type(args[0].value)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	status=ipcbus_value_get(args[0].value,"status");
	if(status&&(!ipcbus_value_as_int(status,&code)||code<200||code>599)){errno=EINVAL;return -1;}
	headers=ipcbus_value_get(args[0].value,"headers");
	if(headers&&ipcbus_value_type(headers)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	body=ipcbus_value_get(args[0].value,"body");
	if(body){
		ipcbus_type type=ipcbus_value_type(body);
		if(type!=IPCBUS_TYPE_NULL&&type!=IPCBUS_TYPE_STRING&&type!=IPCBUS_TYPE_BLOB){
			errno=EINVAL;return -1;
		}
	}
	context->response=ipcbus_value_map();
	if(!context->response)return -1;
	if(ipcbus_value_set(context->response,"status",ipcbus_value_int(code))<0)goto fail;
	if(headers&&ipcbus_value_set(context->response,"headers",script_tree_clone(headers))<0)goto fail;
	if(body&&ipcbus_value_set(context->response,"body",script_tree_clone(body))<0)goto fail;
	return 0;
fail:
	ipcbus_value_free(context->response);context->response=NULL;return -1;
}

static int serializable_result(script*state,ipcbus_result*reply,script_value*result){
	int status=reply->status;
	bool bad=reply->flags&IPCBUS_MSGF_ERROR;
	result->value=ipcbus_view_type(reply->value)?script_tree_import(reply->value):ipcbus_value_null();
	ipcbus_result_release(state->bus,reply);
	if(status<0||bad){errno=status<0&&status>=-4095?-status:EIO;return -1;}
	if(!result->value)return -1;
	if(!script_serializable(result->value,0)){errno=ENOTSUP;return -1;}
	return 0;
}

static int api_bus_call(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const char*path=NULL,*method=NULL;
	ipcbus_result reply={0};
	(void)count;
	if(!script_text_value(args[0].value,&path,NULL)||!script_text_value(args[1].value,&method,NULL)||
		!permission_allows(context->route,path)){errno=EPERM;return -1;}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	if(ipcbus_call_method(state->bus,path,method,args[2].value,&reply)<0)return -1;
	return serializable_result(state,&reply,result);
}

static int api_bus_get(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const char*path=NULL,*property=NULL;
	ipcbus_result reply={0};
	(void)count;
	if(!script_text_value(args[0].value,&path,NULL)||!script_text_value(args[1].value,&property,NULL)||
		!permission_allows(context->route,path)){errno=EPERM;return -1;}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	if(ipcbus_read_property(state->bus,path,property,&reply)<0)return -1;
	return serializable_result(state,&reply,result);
}

static int api_bus_set(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const char*path=NULL,*property=NULL;
	(void)count;(void)result;
	if(!script_text_value(args[0].value,&path,NULL)||!script_text_value(args[1].value,&property,NULL)||
		!permission_allows(context->route,path)){errno=EPERM;return -1;}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	return ipcbus_write_property(state->bus,path,property,args[2].value);
}

static int api_bus_list(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const char*path=NULL;
	ipcbus_result reply={0};
	(void)count;
	if(!script_text_value(args[0].value,&path,NULL)||!permission_allows(context->route,path)){
		errno=EPERM;return -1;
	}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	if(ipcbus_list(state->bus,path,&reply)<0)return -1;
	return serializable_result(state,&reply,result);
}

static int api_conf_get(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const char*path=NULL;
	(void)count;
	if(!script_text_value(args[0].value,&path,NULL)||!permission_allows(context->route,path)){
		errno=EPERM;return -1;
	}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	return conf_get(state->bus,path,&result->value);
}

static int api_conf_set(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const char*path=NULL;
	(void)count;(void)result;
	if(!script_text_value(args[0].value,&path,NULL)||!permission_allows(context->route,path)){
		errno=EPERM;return -1;
	}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	return conf_set(state->bus,path,args[1].value);
}

static int api_conf_delete(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const char*path=NULL;
	(void)count;(void)result;
	if(!script_text_value(args[0].value,&path,NULL)||!permission_allows(context->route,path)){
		errno=EPERM;return -1;
	}
	if(state->bus<0&&(state->bus=ipcbus_create())<0)return -1;
	return conf_delete(state->bus,path);
}

static int api_log(script*state,script_value*args,size_t count,script_value*result){
	script_context*context=script_app_data(state);
	const char*tag=NULL,*message=NULL;
	int64_t level;
	(void)count;(void)result;
	if(!ipcbus_value_as_int(args[0].value,&level)||level<0||level>AUX_LOG_VERBOSE||
		!script_text_value(args[1].value,&tag,NULL)||!script_text_value(args[2].value,&message,NULL)||
		!permission_allows(context->route,"/system/log")){errno=EPERM;return -1;}
	return aux_log((int)level,tag,"%s",message);
}

static const script_api httpd_apis[]={
	{"http.request","",'v',api_request},
	{"http.response","v",'-',api_response},
	{"bus.call","ssv",'v',api_bus_call},
	{"bus.get","ss",'v',api_bus_get},
	{"bus.set","ssv",'-',api_bus_set},
	{"bus.list","s",'v',api_bus_list},
	{"conf.get","s",'v',api_conf_get},
	{"conf.set","sv",'-',api_conf_set},
	{"conf.delete","s",'-',api_conf_delete},
	{"log","iss",'-',api_log},
};

static const script_engine*engine_find(const char*name){
	if(!strcmp(name,"js")||!strcmp(name,"javascript")||!strcmp(name,"quickjs"))return &script_js;
	if(!strcmp(name,"lua"))return &script_lua;
	if(!strcmp(name,"py")||!strcmp(name,"python"))return &script_python;
#ifdef SCRIPT_NATIVE
	if(!strcmp(name,"c"))return &script_c;
#endif
	return NULL;
}

static int read_source(const char*path,char**source,size_t*length){
	FILE*file=fopen(path,"rb");
	char*data=NULL;
	size_t capacity=4096,used=0;
	if(!file)return -1;
	if(!(data=malloc(capacity))){fclose(file);return -1;}
	for(;;){
		size_t got,available;
		if(used==capacity){
			if(capacity>=HTTPD_SCRIPT_SOURCE_MAX){errno=EFBIG;goto fail;}
			if(capacity>HTTPD_SCRIPT_SOURCE_MAX/2U)capacity=HTTPD_SCRIPT_SOURCE_MAX;else capacity*=2U;
			char*next=realloc(data,capacity);
			if(!next)goto fail;
			data=next;
		}
		available=capacity-used;
		got=fread(data+used,1,available,file);
		used+=got;
		if(got<available){
			if(ferror(file))goto fail;
			break;
		}
	}
	fclose(file);data[used]=0;*source=data;*length=used;return 0;
fail:
	{int error=errno;fclose(file);free(data);errno=error;return -1;}
}

static void close_descriptors(int keep){
	struct rlimit limit;
	int maximum=4096;
	if(getrlimit(RLIMIT_NOFILE,&limit)==0&&limit.rlim_cur!=RLIM_INFINITY&&
		limit.rlim_cur<INT_MAX)maximum=(int)limit.rlim_cur;
	for(int fd=3;fd<maximum;fd++)if(fd!=keep)close(fd);
}

static bool child_limits(const httpd_route*route){
	struct rlimit limit;
	uint64_t milliseconds=route->timeout_ms;
	if(route->memory_bytes){
		limit.rlim_cur=limit.rlim_max=(rlim_t)route->memory_bytes;
		if(setrlimit(RLIMIT_AS,&limit)<0)return false;
	}
	limit.rlim_cur=limit.rlim_max=(rlim_t)((milliseconds+999U)/1000U);
	if(setrlimit(RLIMIT_CPU,&limit)<0)return false;
	limit.rlim_cur=limit.rlim_max=64;
	if(setrlimit(RLIMIT_NOFILE,&limit)<0)return false;
	limit.rlim_cur=limit.rlim_max=0;
	if(setrlimit(RLIMIT_CORE,&limit)<0||setrlimit(RLIMIT_FSIZE,&limit)<0)return false;
	if(route->set_gid){
		if(setgroups(0,NULL)<0||setgid(route->gid)<0)return false;
	}
	if(route->set_uid&&setuid(route->uid)<0)return false;
	if(prctl(PR_SET_NO_NEW_PRIVS,1UL,0UL,0UL,0UL)<0)return false;
	umask(077);
	return true;
}

static bool write_all(int fd,const void*data,size_t size){
	const unsigned char*p=data;
	while(size){
		ssize_t sent=write(fd,p,size);
		if(sent>0){p+=sent;size-=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		return false;
	}
	return true;
}

static bool write_frame(int fd,const ipcbus_value*value){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	uint32_t frame_size;
	bool result=false;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_value_write(value,&writer)<0||ipcbus_writer_finish(&writer,&data,&length)<0)goto done;
	if(length>UINT32_MAX){errno=EFBIG;goto done;}
	frame_size=(uint32_t)length;
	if(!write_all(fd,&frame_size,sizeof(frame_size))||!write_all(fd,data,length))goto done;
	result=true;
done:
	ipcbus_writer_fini(&writer);return result;
}

static int wait_readable(int fd,uint64_t deadline){
	for(;;){
		uint64_t now=script_now_ms();
		if(now>=deadline){errno=ETIMEDOUT;return -1;}
		uint64_t left=deadline-now;
		struct pollfd pollfd={.fd=fd,.events=POLLIN};
		int ready=poll(&pollfd,1,left>INT_MAX?INT_MAX:(int)left);
		if(ready>0)return 0;
		if(ready<0&&errno==EINTR)continue;
		if(!ready){errno=ETIMEDOUT;return -1;}
		return -1;
	}
}

static bool read_exact(int fd,void*data,size_t size,uint64_t deadline){
	unsigned char*p=data;
	while(size){
		if(wait_readable(fd,deadline)<0)return false;
		ssize_t got=read(fd,p,size);
		if(got>0){p+=got;size-=(size_t)got;continue;}
		if(got<0&&errno==EINTR)continue;
		if(!got)errno=EPIPE;
		return false;
	}
	return true;
}

static ipcbus_value*read_frame(int fd,uint64_t deadline,size_t limit){
	uint32_t length;
	unsigned char*buffer;
	ipcbus_value*value;
	ipcbus_view view;
	if(!read_exact(fd,&length,sizeof(length),deadline))return NULL;
	if(length>limit){errno=EFBIG;return NULL;}
	if(!(buffer=malloc(length?:1)))return NULL;
	if(length&&!read_exact(fd,buffer,length,deadline)){free(buffer);return NULL;}
	view=ipcbus_view_root(buffer,length,NULL);
	value=ipcbus_view_type(view)?ipcbus_value_from_view(view):NULL;
	free(buffer);
	if(!value)errno=EPROTO;
	return value;
}

static int wait_child(pid_t child,uint64_t deadline){
	int status;
	for(;;){
		pid_t result=waitpid(child,&status,WNOHANG);
		if(result==child)return WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
		if(result<0&&errno!=EINTR)return -1;
		uint64_t now=script_now_ms();
		if(now>=deadline){kill(child,SIGKILL);while(waitpid(child,&status,0)<0&&errno==EINTR);errno=ETIMEDOUT;return -1;}
		uint64_t left=deadline-now;
		poll(NULL,0,left>10U?10:(int)left);
	}
}

int httpd_script(
	const httpd_route*route,const httpd_config*config,const httpd_request*request,
	const char*query,const char*remote,
	ipcbus_value**response,uint64_t*deadline
){
	ipcbus_value*request_value=NULL;
	char*source=NULL;
	size_t source_length=0;
	int sockets[2]={-1,-1},status=0,result=-1;
	pid_t child=-1;
	(void)config;(void)query;
	*response=NULL;
	if(!engine_find(route->engine)){errno=EOPNOTSUPP;return -1;}
	if(!strcmp(route->engine,"c")&&!route->trusted){errno=EPERM;return -1;}
	if(httpd_request_value(request,route->path,remote,&request_value)<0||
		read_source(route->file,&source,&source_length)<0)goto done;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,sockets)<0)goto done;
	if((child=fork())<0)goto done;
	if(!child){
		const script_engine*engine=engine_find(route->engine);
		script state={.bus=-1};
		script_context context={.request=request_value,.route=route,.deadline=*deadline};
		extern void mp_stack_set_top(void*);
		mp_stack_set_top(&child);
		status=1;
		close(sockets[0]);close_descriptors(sockets[1]);
		if(!child_limits(route))goto child_fail;
		script_set_restricted(&state,true);
		script_set_app_apis(&state,httpd_apis,sizeof(httpd_apis)/sizeof(*httpd_apis),&context);
		if(engine->init(&state)<0)goto child_fail;
		if(engine->eval(&state,source,source_length,route->file,false)<0)goto child_destroy;
		if(!context.response){errno=EIO;goto child_destroy;}
		if(!write_frame(sockets[1],context.response))goto child_destroy;
		status=0;
child_destroy:
		ipcbus_value_free(context.response);
		script_shutdown(&state);engine->destroy(&state);
		_exit(status?1:0);
child_fail:
		script_shutdown(&state);engine->destroy(&state);
		_exit(1);
	}
	close(sockets[1]);sockets[1]=-1;
	*response=read_frame(sockets[0],*deadline,route->max_response+HTTPD_SCRIPT_FRAME_MAX);
	if(!*response){
		int error=errno?:EIO;
		kill(child,SIGKILL);while(waitpid(child,&status,0)<0&&errno==EINTR);
		child=-1;errno=error;goto done;
	}
	int child_status=wait_child(child,*deadline);
	child=-1;
	if(child_status<0){ipcbus_value_free(*response);*response=NULL;goto done;}
	if(child_status){ipcbus_value_free(*response);*response=NULL;errno=EIO;goto done;}
	result=0;
done:
	{int error=errno;
	if(child>0){kill(child,SIGKILL);while(waitpid(child,&status,0)<0&&errno==EINTR);}
	if(sockets[0]>=0)close(sockets[0]);
	if(sockets[1]>=0)close(sockets[1]);
	free(source);ipcbus_value_free(request_value);errno=error;}
	return result;
}
