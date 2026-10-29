/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"httpd-script-private.h"
#include<sys/prctl.h>

#define HTTPD_SCRIPT_SOURCE_MAX (16U*1024U*1024U)
#define HTTPD_SCRIPT_HEADERS 32U
#define HTTPD_SCRIPT_FRAME_MAX (64U*1024U)
#define HTTPD_SCRIPT_APIS 32U

bool httpd_script_text(const ipcbus_value*value,const char**text,size_t*length){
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

bool httpd_script_permission(const httpd_route*route,const char*path){
	if(!path||path[0]!='/')return false;
	for(size_t i=0;i<route->permission_count;i++){
		size_t length=strlen(route->permissions[i]);
		if(!strncmp(path,route->permissions[i],length)&&
			(path[length]==0||path[length]=='/'||route->permissions[i][length-1]=='/'))return true;
	}
	return false;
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
	const script_backend*backend=script_backend_find(route->engine);
	script_api apis[HTTPD_SCRIPT_APIS];
	ipcbus_value*request_value=NULL;
	char*source=NULL;
	size_t source_length=0,api_count=0;
	int sockets[2]={-1,-1},status=0,result=-1;
	pid_t child=-1;
	(void)config;(void)query;
	*response=NULL;
	if(!backend||!backend->engine){errno=EOPNOTSUPP;return -1;}
	if(!(backend->capabilities&SCRIPT_BACKEND_SANDBOXED)&&!route->trusted){errno=EPERM;return -1;}
	USER_INITDATA_FOREACH(USER_INITDATA_HTTPD_API,item)
		if(api_count<HTTPD_SCRIPT_APIS)apis[api_count++]=*(const script_api*)item->value;
	if(httpd_request_value(request,route->path,remote,&request_value)<0||
		read_source(route->file,&source,&source_length)<0)goto done;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,sockets)<0)goto done;
	if((child=fork())<0)goto done;
	if(!child){
		const script_engine*engine=backend->engine;
		script state={.bus=-1};
		httpd_script_context context={.request=request_value,.route=route,.deadline=*deadline};
		extern void mp_stack_set_top(void*);
		mp_stack_set_top(&child);
		status=1;
		close(sockets[0]);close_descriptors(sockets[1]);
		if(!child_limits(route))goto child_fail;
		script_set_restricted(&state,true);
		script_set_app_apis(&state,apis,api_count,&context);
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
