/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"httpd-script-private.h"
#include<sys/prctl.h>
#include<syscall.h>

#define HTTPD_SCRIPT_SOURCE_MAX (16U*1024U*1024U)
#define HTTPD_SCRIPT_HEADERS 32U
#define HTTPD_SCRIPT_FRAME_MAX (64U*1024U)
#define HTTPD_SCRIPT_APIS 32U
#define HTTPD_SYS_CLOSE_RANGE 436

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

static bool close_descriptor_range(unsigned first,unsigned last){
	if(first>last)return true;
	intn_t result=syscall(HTTPD_SYS_CLOSE_RANGE,(uintn_t)first,(uintn_t)last,0);
	if(result==0)return true;
	errno=(int)-result;
	return false;
}

static bool close_descriptors(int keep){
	unsigned descriptor=(unsigned)keep;
	if(descriptor<3)return false;
	return close_descriptor_range(3,descriptor-1)&&
		close_descriptor_range(descriptor+1,UINT_MAX);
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

static bool write_all(int fd,const void*data,size_t size,uint64_t deadline){
	const unsigned char*p=data;
	while(size){
		uint64_t now=script_now_ms();
		if(now>=deadline){errno=ETIMEDOUT;return false;}
		struct pollfd event={.fd=fd,.events=POLLOUT};
		int ready=poll(&event,1,(int)(deadline-now));
		if(ready<0&&errno==EINTR)continue;
		if(ready<=0){errno=ready?errno:ETIMEDOUT;return false;}
		ssize_t sent=send(fd,p,size,MSG_DONTWAIT|MSG_NOSIGNAL);
		if(sent>0){p+=sent;size-=(size_t)sent;continue;}
		if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK))continue;
		if(sent<0&&errno==EINTR)continue;
		return false;
	}
	return true;
}

static bool write_frame(int fd,const ipcbus_value*value,uint64_t deadline){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	uint32_t frame_size;
	bool result=false;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_value_write(value,&writer)<0||ipcbus_writer_finish(&writer,&data,&length)<0)goto done;
	if(length>UINT32_MAX){errno=EFBIG;goto done;}
	frame_size=(uint32_t)length;
	if(!write_all(fd,&frame_size,sizeof(frame_size),deadline)||
		!write_all(fd,data,length,deadline))goto done;
	result=true;
done:
	ipcbus_writer_fini(&writer);return result;
}

static int wait_readable(int fd,uint64_t deadline){
	for(;;){
		uint64_t now=script_now_ms();
		bool expired=now>=deadline;
		uint64_t left=expired?0:deadline-now;
		struct pollfd pollfd={.fd=fd,.events=POLLIN};
		int ready=poll(&pollfd,1,left>INT_MAX?INT_MAX:(int)left);
		if(ready>0)return 0;
		if(ready<0&&errno==EINTR){
			if(expired){errno=ETIMEDOUT;return -1;}
			continue;
		}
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
		if(now>=deadline){
			kill(child,SIGKILL);
			while(waitpid(child,&status,0)<0&&errno==EINTR){}
			errno=ETIMEDOUT;
			return -1;
		}
		uint64_t left=deadline-now;
		poll(NULL,0,left>10U?10:(int)left);
	}
}

static bool script_job_init(httpd_script_job*job,const httpd_route*route,
	const httpd_config*config,uint64_t deadline){
	size_t limit=config->max_request;
	memset(job,0,sizeof(*job));
	if(strlen(route->path)>=sizeof(job->path)||strlen(route->engine)>=sizeof(job->engine)||
		strlen(route->file)>=sizeof(job->file)||
		route->permission_count>HTTPD_MAX_PERMISSIONS){errno=EINVAL;return false;}
	snprintf(job->path,sizeof(job->path),"%s",route->path);
	snprintf(job->engine,sizeof(job->engine),"%s",route->engine);
	snprintf(job->file,sizeof(job->file),"%s",route->file);
	for(size_t i=0;i<route->permission_count;i++){
		if(strlen(route->permissions[i])>=sizeof(job->permissions[i])){errno=EINVAL;return false;}
		snprintf(job->permissions[i],sizeof(job->permissions[i]),"%s",route->permissions[i]);
	}
	job->permission_count=route->permission_count;
	job->timeout_ms=route->timeout_ms;
	job->memory_bytes=route->memory_bytes;
	job->max_response=route->max_response;
	job->deadline=deadline;
	job->uid=route->uid;job->gid=route->gid;
	job->set_uid=route->set_uid;job->set_gid=route->set_gid;
	job->trusted=route->trusted;
	if(limit>SIZE_MAX-config->max_header)goto overflow;
	limit+=config->max_header;
	if(limit>SIZE_MAX-config->max_body)goto overflow;
	limit+=config->max_body;
	if(limit>SIZE_MAX-HTTPD_SCRIPT_FRAME_MAX)goto overflow;
	job->request_limit=limit+HTTPD_SCRIPT_FRAME_MAX;
	return true;
overflow:
	errno=EOVERFLOW;
	return false;
}

static bool script_job_route(const httpd_script_job*job,httpd_route*route){
	memset(route,0,sizeof(*route));
	if(job->permission_count>HTTPD_MAX_PERMISSIONS)return false;
	snprintf(route->path,sizeof(route->path),"%s",job->path);
	snprintf(route->engine,sizeof(route->engine),"%s",job->engine);
	snprintf(route->file,sizeof(route->file),"%s",job->file);
	for(size_t i=0;i<job->permission_count;i++)
		snprintf(route->permissions[i],sizeof(route->permissions[i]),"%s",job->permissions[i]);
	route->permission_count=job->permission_count;
	route->timeout_ms=job->timeout_ms;
	route->memory_bytes=job->memory_bytes;
	route->max_response=job->max_response;
	route->uid=job->uid;route->gid=job->gid;
	route->set_uid=job->set_uid;route->set_gid=job->set_gid;
	route->trusted=job->trusted;
	return true;
}

int httpd_script_worker_main(int fd){
	httpd_script_job*job=NULL;
	httpd_route*route=NULL;
	script_api apis[HTTPD_SCRIPT_APIS];
	ipcbus_value*request_value=NULL;
	script state={.bus=-1};
	httpd_script_context context={0};
	const script_backend*backend=NULL;
	const script_engine*engine=NULL;
	char*source=NULL;
	size_t source_length=0,api_count=0;
	int result=2;
	bool initialized=false;
#ifdef CONFIG_SCRIPT_MICROPYTHON
	extern void mp_stack_set_top(void*);
#endif
	if(!close_descriptors(fd))return 2;
	if(!(job=malloc(sizeof(*job)))||!(route=malloc(sizeof(*route))))return 2;
	if(!read_exact(fd,job,sizeof(*job),UINT64_MAX))return 2;
	job->path[sizeof(job->path)-1]=job->engine[sizeof(job->engine)-1]=0;
	job->file[sizeof(job->file)-1]=0;
	for(size_t i=0;i<HTTPD_MAX_PERMISSIONS;i++)
		job->permissions[i][sizeof(job->permissions[i])-1]=0;
	if(!script_job_route(job,route))goto done;
	backend=script_backend_find(route->engine);
	if(!backend||!(engine=backend->engine)){errno=EOPNOTSUPP;goto done;}
	if(!(backend->capabilities&SCRIPT_BACKEND_SANDBOXED)&&!route->trusted){errno=EPERM;goto done;}
	if(read_source(route->file,&source,&source_length)<0)goto done;
	if(!child_limits(route))goto done;
	if(!(request_value=read_frame(fd,job->deadline,job->request_limit)))goto done;
	USER_INITDATA_FOREACH(USER_INITDATA_HTTPD_API,item)
		if(api_count<HTTPD_SCRIPT_APIS)apis[api_count++]=*(const script_api*)item->value;
	context.request=request_value;context.route=route;context.deadline=job->deadline;
#ifdef CONFIG_SCRIPT_MICROPYTHON
	mp_stack_set_top(&state);
#endif
	script_set_restricted(&state,true);
	script_set_app_apis(&state,apis,api_count,&context);
	if(engine->init(&state)<0)goto done;
	initialized=true;
	if(engine->eval(&state,source,source_length,route->file,false)<0)goto done;
	if(!context.response){errno=EIO;goto done;}
	if(!write_frame(fd,context.response,context.deadline))goto done;
	result=0;
done:
	{int error=errno;
	ipcbus_value_free(context.response);
	script_shutdown(&state);
	if(initialized)engine->destroy(&state);
	free(source);ipcbus_value_free(request_value);
	free(route);free(job);
	errno=error;}
	return result;
}

int httpd_script(
	const httpd_route*route,const httpd_config*config,const httpd_request*request,
	const char*query,const char*remote,
	ipcbus_value**response,uint64_t*deadline
){
	const script_backend*backend=script_backend_find(route->engine);
	ipcbus_value*request_value=NULL;
	httpd_script_job*job=NULL;
	int sockets[2]={-1,-1},status=0,result=-1;
	pid_t child=-1;
	(void)query;
	*response=NULL;
	if(!backend||!backend->engine){errno=EOPNOTSUPP;return -1;}
	if(!(backend->capabilities&SCRIPT_BACKEND_SANDBOXED)&&!route->trusted){errno=EPERM;return -1;}
	if(!(job=malloc(sizeof(*job)))||!script_job_init(job,route,config,*deadline)||
		httpd_request_value(request,route->path,remote,&request_value)<0)goto done;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,sockets)<0)goto done;
	if((child=fork())<0)goto done;
	if(!child){
		char descriptor[16];
		char*const arguments[]={"nettools","--httpd-script-worker",descriptor,NULL};
		char*const environment[]={"PATH=/bin","HOME=/","LANG=C",NULL};
		int flags=fcntl(sockets[1],F_GETFD);
		close(sockets[0]);
		if(flags<0||fcntl(sockets[1],F_SETFD,flags&~FD_CLOEXEC)<0)_exit(126);
		snprintf(descriptor,sizeof(descriptor),"%d",sockets[1]);
		execve("/bin/nettools",arguments,environment);
		_exit(126);
	}
	close(sockets[1]);sockets[1]=-1;
	if(!write_all(sockets[0],job,sizeof(*job),*deadline)||
		!write_frame(sockets[0],request_value,*deadline))goto done;
	*response=read_frame(sockets[0],*deadline,route->max_response+HTTPD_SCRIPT_FRAME_MAX);
	if(!*response){
		int error=errno?:EIO;
		error=httpd_script_read_error(error,*deadline,script_now_ms());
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
	free(job);ipcbus_value_free(request_value);errno=error;}
	return result;
}
