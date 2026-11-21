/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * bugreport: collect diagnostics for one problem report.
 */

#include"toolbox.h"
#include"bugreport-file.h"
#include<getopt.h>
#include<limits.h>
#include<sys/resource.h>
#include<sys/utsname.h>
#include<poll.h>

#ifndef PATH_MAX
#define PATH_MAX 1024U
#endif
#define BUGREPORT_LIMIT (16U*1024U*1024U)
#define BUGREPORT_TOTAL (64U*1024U*1024U)
#define BUGREPORT_MANIFEST_LIMIT (1024U*1024U)
#define BUGREPORT_MIN_TOTAL (4U*1024U)
#define BUGREPORT_MAX_TOTAL (256U*1024U*1024U)
#define BUGREPORT_TIMEOUT 10000U
#define BUGREPORT_MAX_TIMEOUT 60000U
#define BUGREPORT_PATH_LIMIT 512
#define TAR_BLOCK 512U

typedef struct tar_header{
	char name[100];
	char mode[8];
	char uid[8];
	char gid[8];
	char size[12];
	char mtime[12];
	char checksum[8];
	char typeflag;
	char linkname[100];
	char magic[6];
	char version[2];
	char uname[32];
	char gname[32];
	char devmajor[8];
	char devminor[8];
	char prefix[155];
	char padding[12];
}cdecl_attr_packed tar_header;

typedef struct tar_writer{
	int fd;
	bool failed;
}tar_writer;

typedef struct path_list{
	char**items;
	size_t count,capacity;
}path_list;

typedef struct budget{
	uint64_t limit,used;
	bool truncated;
}budget;

typedef struct manifest{
	int fd;
	uint64_t limit,used;
	bool truncated;
}manifest;

typedef struct run_result{
	int status;
	bool timed_out;
	bool truncated;
}run_result;

typedef int(*child_fn)(void*);

static_assert(sizeof(tar_header)==TAR_BLOCK,"tar header size mismatch");
static char run_external_buffer[4096];

static int temp_path(const char*directory,const char*name,char*path,size_t size){
	if(snprintf(path,size,"%s/%s",directory,name)>=(int)size){
		errno=ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static void tar_octal(char*field,size_t size,unsigned long long value){
	snprintf(field,size,"%0*llo",(int)size-1,value);
}

static int tar_header_write(tar_writer*tar,const char*name,size_t size,
	mode_t mode,char typeflag,time_t mtime){
	tar_header header;
	unsigned long long checksum=0;
	if(tar->failed)return -1;
	if(!name||!*name||strlen(name)>=sizeof(header.name)){
		errno=ENAMETOOLONG;
		tar->failed=true;
		return -1;
	}
	memzero(&header,sizeof(header));
	memcpy(header.name,name,strlen(name));
	tar_octal(header.mode,sizeof(header.mode),mode&0777);
	tar_octal(header.uid,sizeof(header.uid),0);
	tar_octal(header.gid,sizeof(header.gid),0);
	tar_octal(header.size,sizeof(header.size),size);
	tar_octal(header.mtime,sizeof(header.mtime),(unsigned long long)mtime);
	memset(header.checksum,' ',sizeof(header.checksum));
	header.typeflag=typeflag;
	memcpy(header.magic,"ustar",5);
	memcpy(header.version,"00",2);
	memcpy(header.uname,"root",4);
	memcpy(header.gname,"root",4);
	for(size_t i=0;i<sizeof(header);i++)checksum+=(unsigned char)((const char*)&header)[i];
	snprintf(header.checksum,sizeof(header.checksum),"%06llo",checksum);
	header.checksum[6]=0;
	header.checksum[7]=' ';
	if(full_write(tar->fd,&header,sizeof(header))<0){
		tar->failed=true;
		return -1;
	}
	return 0;
}

static int tar_padding(tar_writer*tar,size_t size){
	static const char zeros[TAR_BLOCK];
	size_t left=size%TAR_BLOCK;
	if(!left)return 0;
	if(full_write(tar->fd,zeros,TAR_BLOCK-left)<0){
		tar->failed=true;
		return -1;
	}
	return 0;
}

static int tar_add_directory(tar_writer*tar,const char*name){
	char directory[100];
	size_t length=strlen(name);
	if(length+2>sizeof(directory)){
		errno=ENAMETOOLONG;
		tar->failed=true;
		return -1;
	}
	memcpy(directory,name,length);
	if(!length||directory[length-1]!='/')directory[length++]='/';
	directory[length]=0;
	return tar_header_write(tar,directory,0,0700,'5',time(NULL));
}

static int tar_add_stream(tar_writer*tar,const char*name,int fd,size_t size,time_t mtime){
	char buffer[2048];
	size_t left=size;
	if(tar_header_write(tar,name,size,0600,'0',mtime)<0)return -1;
	while(left){
		size_t want=left<sizeof(buffer)?left:sizeof(buffer);
		ssize_t got=read(fd,buffer,want);
		if(got<0&&errno==EINTR)continue;
		if(got<=0){tar->failed=true;errno=EIO;return -1;}
		if(full_write(tar->fd,buffer,(size_t)got)<0){tar->failed=true;return -1;}
		left-=(size_t)got;
	}
	return tar_padding(tar,size);
}

static int tar_add_file(tar_writer*tar,const char*name,const char*path){
	struct stat st;
	int fd,result;
	if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)return -1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<0||
	   (uint64_t)st.st_size>BUGREPORT_LIMIT){
		close(fd);
		errno=EFBIG;
		return -1;
	}
	result=tar_add_stream(tar,name,fd,(size_t)st.st_size,st.st_mtime);
	close(fd);
	return result;
}

static int tar_finish(tar_writer*tar){
	static const char zeros[TAR_BLOCK*2U];
	if(tar->failed)return -1;
	if(full_write(tar->fd,zeros,sizeof(zeros))<0)return -1;
	return 0;
}

static uint64_t budget_cap(const budget*b,uint64_t member){
	uint64_t left=b->limit>b->used?b->limit-b->used:0;
	return left<member?left:member;
}

static int budget_file(budget*b,int fd,uint64_t cap,bool truncated,uint64_t*bytes){
	struct stat st;
	uint64_t size;
	if(fstat(fd,&st)<0||st.st_size<0)return -1;
	size=(uint64_t)st.st_size;
	if(size>cap){
		if(ftruncate(fd,(off_t)cap)<0)return -1;
		size=cap;
		truncated=true;
	}
	b->used+=size;
	if(truncated||b->used>=b->limit)b->truncated=true;
	if(bytes)*bytes=size;
	return 0;
}

static void manifest_add(manifest*m,const char*format,...){
	char line[1024];
	va_list ap;
	int length;
	if(!m||m->truncated)return;
	va_start(ap,format);
	length=vsnprintf(line,sizeof(line),format,ap);
	va_end(ap);
	if(length<0)return;
	if((size_t)length>=sizeof(line))length=sizeof(line)-1;
	if(m->used+(uint64_t)length+1U>m->limit){
		m->truncated=true;
		return;
	}
	if(full_write(m->fd,line,(size_t)length)<0||full_write(m->fd,"\n",1)<0){
		m->truncated=true;
		return;
	}
	m->used+=(uint64_t)length+1U;
}

static int manifest_open(int dirfd,manifest*m,uint64_t limit,uint64_t total,int timeout){
	if((m->fd=bugreport_open_temp(dirfd,"manifest.txt"))<0)return -1;
	m->limit=limit,m->used=0,m->truncated=false;
	manifest_add(m,"AuxiliaryOS bugreport 1");
	manifest_add(m,"archive: sensitive system diagnostics");
	manifest_add(m,"limits: member=%u total=%llu timeout_ms=%d",
		BUGREPORT_LIMIT,(unsigned long long)total,timeout);
	return 0;
}

static int manifest_close(manifest*m){
	if(m->fd<0)return 0;
	if(m->truncated&&m->limit>m->used+24U){
		static const char text[]="manifest: truncated\n";
		(void)full_write(m->fd,text,sizeof(text)-1);
	}
	if(close(m->fd)<0){m->fd=-1;return -1;}
	m->fd=-1;
	return 0;
}

static uint64_t monotonic_ms(void){
	timespec now={0};
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static int wait_process(pid_t pid,int timeout,run_result*result){
	uint64_t deadline=monotonic_ms()+(uint64_t)timeout;
	for(;;){
		pid_t got=waitpid(pid,&result->status,WNOHANG);
		if(got==pid)break;
		if(got<0&&errno!=EINTR){
			(void)kill(pid,SIGKILL);
			while(waitpid(pid,&result->status,0)<0&&errno==EINTR);
			return -1;
		}
		if(monotonic_ms()>=deadline){
			(void)kill(pid,SIGKILL);
			while(waitpid(pid,&result->status,0)<0&&errno==EINTR);
			result->timed_out=true;
			result->truncated=true;
			break;
		}
		usleep(5000);
	}
	if(WIFSIGNALED(result->status)&&WTERMSIG(result->status)==SIGXFSZ)
		result->truncated=true;
	return 0;
}

static int run_function(child_fn fn,void*arg,uint64_t limit,int timeout,run_result*result){
	struct rlimit file={limit,limit};
	pid_t pid=fork();
	if(pid<0)return -1;
	if(!pid){
		int r;
		(void)setrlimit(RLIMIT_FSIZE,&file);
		r=fn(arg);
		_exit(r<0?(-r<256?-r:1):r<256?r:1);
	}
	return wait_process(pid,timeout,result);
}

static int run_function_stream(int fd,child_fn fn,uint64_t limit,
	int timeout,run_result*result){
	struct rlimit file={limit,limit};
	int output[2];
	pid_t pid,waited;
	bool eof=false,exited=false,killed=false,group=false;
	uint64_t written=0,deadline;
	if(!result||pipe2(output,O_CLOEXEC)<0)return -1;
	pid=fork();
	if(pid<0){int saved=errno;close(output[0]);close(output[1]);errno=saved;return -1;}
	if(!pid){
		int child_fd=output[1];
		(void)setpgid(0,0);
		(void)setrlimit(RLIMIT_FSIZE,&file);
		close(output[0]);
		int status=fn(&child_fd);
		_exit(status<0?(-status<256?-status:1):status<256?status:1);
	}
	if(setpgid(pid,pid)==0||errno==EACCES||errno==EPERM)group=true;
	close(output[1]);
	memzero(result,sizeof(*result));
	deadline=monotonic_ms()+(uint64_t)timeout;
	while(!eof||!exited){
		struct pollfd ready={.fd=output[0],.events=POLLIN};
		int wait_ms=50;
		uint64_t now=monotonic_ms();
		if(!killed&&now>=deadline){
			if(group)(void)kill(-pid,SIGKILL);
			(void)kill(pid,SIGKILL);
			killed=true;result->timed_out=true;result->truncated=true;
		}else if(!killed&&deadline>now){
			uint64_t left=deadline-now;
			if(left<(uint64_t)wait_ms)wait_ms=(int)left;
		}
		if(!eof){
			int ready_result=poll(&ready,1,wait_ms);
			if(ready_result<0&&errno!=EINTR){
				if(!killed){if(group)(void)kill(-pid,SIGKILL);(void)kill(pid,SIGKILL);killed=true;}
				result->truncated=true;
			}else if(ready_result>0&&(ready.revents&(POLLIN|POLLHUP|POLLERR))){
				ssize_t got=read(output[0],run_external_buffer,sizeof(run_external_buffer));
				if(got<0&&errno!=EINTR){result->truncated=true;got=0;}
				if(got==0)eof=true;
				else if(got>0){
					uint64_t room=written<limit?limit-written:0;
					size_t keep=(uint64_t)got<room?(size_t)got:(size_t)room;
					if(keep&&full_write(fd,run_external_buffer,keep)<0){result->truncated=true;keep=0;}
					written+=(uint64_t)keep;
					if(keep!=(size_t)got||written>=limit){
						result->truncated=true;
						if(!killed){if(group)(void)kill(-pid,SIGKILL);(void)kill(pid,SIGKILL);killed=true;}
					}
				}
			}
		}
		if(!exited){
			waited=waitpid(pid,&result->status,WNOHANG);
			if(waited==pid)exited=true;
			else if(waited<0&&errno!=EINTR){
				if(group)(void)kill(-pid,SIGKILL);
				(void)kill(pid,SIGKILL);
				killed=true;result->truncated=true;
				while(waitpid(pid,&result->status,0)<0&&errno==EINTR);
				exited=true;
			}
		}
	}
	close(output[0]);
	return 0;
}

static __attribute__((noinline)) int run_external(int fd,char*const argv[],uint64_t limit,int timeout,run_result*result){
	char*envp[]={"PATH=/bin",NULL};
	struct rlimit file={limit,limit};
	int output[2];
	pid_t pid,waited;
	bool eof=false,exited=false,killed=false,group=false;
	uint64_t written=0,deadline;
	if(!result||pipe2(output,O_CLOEXEC)<0)return -1;
	pid=fork();
	if(pid<0){int saved=errno;close(output[0]);close(output[1]);errno=saved;return -1;}
	if(!pid){
		(void)setpgid(0,0);
		(void)setrlimit(RLIMIT_FSIZE,&file);
		close(output[0]);
		if(dup2(output[1],STDOUT_FILENO)<0||dup2(output[1],STDERR_FILENO)<0)_exit(126);
		if(output[1]>STDERR_FILENO)close(output[1]);
		execve(argv[0],argv,envp);
		_exit(127);
	}
	if(setpgid(pid,pid)==0||errno==EACCES||errno==EPERM)group=true;
	close(output[1]);
	memzero(result,sizeof(*result));
	deadline=monotonic_ms()+(uint64_t)timeout;
	while(!eof||!exited){
		struct pollfd ready={.fd=output[0],.events=POLLIN};
		int wait_ms=50;
		uint64_t now=monotonic_ms();
		if(!killed&&now>=deadline){
			if(group)(void)kill(-pid,SIGKILL);
			(void)kill(pid,SIGKILL);
			killed=true;
			result->timed_out=true;
			result->truncated=true;
		}else if(!killed&&deadline>now){
			uint64_t left=deadline-now;
			if(left<(uint64_t)wait_ms)wait_ms=(int)left;
		}
		if(!eof){
			int ready_result=poll(&ready,1,wait_ms);
			if(ready_result<0&&errno!=EINTR){
				if(!killed){
					if(group)(void)kill(-pid,SIGKILL);
					(void)kill(pid,SIGKILL);
					killed=true;
				}
				result->truncated=true;
			}else if(ready_result>0&&(ready.revents&(POLLIN|POLLHUP|POLLERR))){
				ssize_t got=read(output[0],run_external_buffer,
					sizeof(run_external_buffer));
				if(got<0&&errno!=EINTR){
					result->truncated=true;
					got=0;
				}
				if(got==0){
					eof=true;
				}else if(got>0){
					uint64_t room=written<limit?limit-written:0;
					size_t keep=(uint64_t)got<room?(size_t)got:(size_t)room;
					if(keep&&full_write(fd,run_external_buffer,keep)<0){
						result->truncated=true;
						keep=0;
					}
					written+=(uint64_t)keep;
					if(keep!=(size_t)got||written>=limit){
						result->truncated=true;
						if(!killed){
							if(group)(void)kill(-pid,SIGKILL);
							(void)kill(pid,SIGKILL);
							killed=true;
						}
					}
				}
			}
		}
		if(!exited){
			waited=waitpid(pid,&result->status,WNOHANG);
			if(waited==pid)exited=true;
			else if(waited<0&&errno!=EINTR){
				if(group)(void)kill(-pid,SIGKILL);
				(void)kill(pid,SIGKILL);
				killed=true;
				result->truncated=true;
				while(waitpid(pid,&result->status,0)<0&&errno==EINTR);
				exited=true;
			}
		}
	}
	close(output[0]);
	return 0;
}

static void result_text(const run_result*result,char*text,size_t size){
	if(result->timed_out)snprintf(text,size,"timeout");
	else if(WIFEXITED(result->status))snprintf(text,size,"exit=%d",WEXITSTATUS(result->status));
	else if(WIFSIGNALED(result->status))snprintf(text,size,"signal=%d",WTERMSIG(result->status));
	else snprintf(text,size,"status=%d",result->status);
}

static __attribute__((noinline)) int capture_add_file(const char*directory,int dirfd,
	const char*name,char*const argv[],tar_writer*tar,manifest*log,budget*space,int timeout){
	static char path[PATH_MAX];
	char status[32];
	uint64_t cap=budget_cap(space,BUGREPORT_LIMIT),bytes=0;
	run_result result={0};
	int fd;
	if(!cap){
		space->truncated=true;
		manifest_add(log,"capture %s: skipped budget",name);
		return 0;
	}
	if((fd=bugreport_open_temp(dirfd,name))<0)return -1;
	if(run_external(fd,argv,cap,timeout,&result)<0){close(fd);return -1;}
	if(budget_file(space,fd,cap,result.truncated,&bytes)<0){close(fd);return -1;}
	result_text(&result,status,sizeof(status));
	manifest_add(log,"capture %s: %s bytes=%llu truncated=%s",name,status,
		(unsigned long long)bytes,result.truncated?"yes":"no");
	if(close(fd)<0)return -1;
	if(temp_path(directory,name,path,sizeof(path))<0)return -1;
	return tar_add_file(tar,name,path)<0?-1:1;
}

static int path_list_add(path_list*list,const char*path){
	char*copy;
	for(size_t i=0;i<list->count;i++)if(!strcmp(list->items[i],path))return 0;
	if(list->count>=list->capacity){
		size_t capacity=list->capacity?list->capacity*2U:32U;
		char**grown;
		if(capacity>BUGREPORT_PATH_LIMIT)capacity=BUGREPORT_PATH_LIMIT;
		if(capacity<=list->capacity)return 0;
		if(!(grown=realloc(list->items,capacity*sizeof(*grown))))return -1;
		list->items=grown;
		list->capacity=capacity;
	}
	if(!(copy=strdup(path)))return -1;
	list->items[list->count++]=copy;
	return 0;
}

static void path_list_free(path_list*list){
	for(size_t i=0;i<list->count;i++)free(list->items[i]);
	free(list->items);
	memzero(list,sizeof(*list));
}

static int collect_bus_paths(int bus,path_list*list){
	ipcbus_list_cursor cursor={0};
	if(bus<0)return -1;
	do{
		ipcbus_result result={.timeout_ms=1000};
		if(ipcbus_list_page(bus,"/",&cursor,&result)<0){
			ipcbus_result_release(bus,&result);
			return -1;
		}
		for(size_t i=0;i<ipcbus_view_count(result.value);i++){
			ipcbus_view row=ipcbus_view_at(result.value,i);
			const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			int64_t kind=0,error=0;
			if(!ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind)||
			   kind!=IPCBUS_OBJ_PROPERTY)continue;
			if(ipcbus_view_int(ipcbus_view_get(row,"error"),&error)&&error)continue;
			if(path&&path_list_add(list,path)<0){
				ipcbus_result_release(bus,&result);
				return -1;
			}
		}
		ipcbus_result_release(bus,&result);
		if(cursor.done)break;
	}while(1);
	return 0;
}

static const char*property_type(ipcbus_view value){
	switch(ipcbus_view_type(value)){
		case IPCBUS_TYPE_NULL:return "null";
		case IPCBUS_TYPE_BOOL:return "bool";
		case IPCBUS_TYPE_INTEGER:return "integer";
		case IPCBUS_TYPE_NUMBER:return "number";
		case IPCBUS_TYPE_STRING:return "string";
		case IPCBUS_TYPE_BLOB:return "blob";
		case IPCBUS_TYPE_ARRAY:return "array";
		case IPCBUS_TYPE_MAP:return "map";
		case IPCBUS_TYPE_FD:return "fd";
		case IPCBUS_TYPE_SHM:return "shm";
		default:return "invalid";
	}
}

static void property_print(FILE*file,const char*name,size_t name_length,ipcbus_view value){
	int64_t integer=0;
	double number=0;
	bool boolean=false;
	size_t length=0;
	const char*text;
	fprintf(file,"%.*s = ",(int)name_length,name);
	switch(ipcbus_view_type(value)){
		case IPCBUS_TYPE_NULL:fputs("null",file);break;
		case IPCBUS_TYPE_BOOL:
			if(ipcbus_view_bool(value,&boolean))fputs(boolean?"true":"false",file);
			break;
		case IPCBUS_TYPE_INTEGER:
			if(ipcbus_view_int(value,&integer))fprintf(file,"%lld",(long long)integer);
			break;
		case IPCBUS_TYPE_NUMBER:
			if(ipcbus_view_number(value,&number))fprintf(file,"%.17g",number);
			break;
		case IPCBUS_TYPE_STRING:
			if((text=ipcbus_view_string(value,&length)))fwrite(text,1,length,file);
			break;
		case IPCBUS_TYPE_BLOB:
			if(ipcbus_view_blob(value,&length))fprintf(file,"<%zu bytes>",length);
			break;
		case IPCBUS_TYPE_ARRAY:
		case IPCBUS_TYPE_MAP:
			fprintf(file,"<%s %zu>",property_type(value),ipcbus_view_count(value));
			break;
		default:fprintf(file,"<%s>",property_type(value));break;
	}
	fputc('\n',file);
}

static int property_worker(void*opaque){
	int fd=*(int*)opaque,bus,result=0,saved;
	path_list paths={0};
	FILE*file=fdopen(fd,"w");
	if(!file)return -errno;
	/* Keep the property stream unbuffered so RLIMIT_FSIZE caps it live. */
	if(setvbuf(file,NULL,_IONBF,0)<0){int error=errno;fclose(file);return -error;}
#ifdef CONFIG_SELFTEST
	if(getenv("BUGREPORT_TEST_PROPERTY_STREAM")){
		static char fill[4096];
		memset(fill,'P',sizeof(fill));
		for(;;)if(fwrite(fill,1,sizeof(fill),file)!=sizeof(fill))break;
	}
#endif
	if((bus=ipcbus_create())<0){saved=errno;fclose(file);return -saved;}
	if(collect_bus_paths(bus,&paths)<0){result=-errno;goto out;}
	for(size_t i=0;i<paths.count;i++){
		ipcbus_result props={.timeout_ms=1000};
		fprintf(file,"### %s\n",paths.items[i]);
		if(ipcbus_read_properties(bus,paths.items[i],&props)<0){
			fprintf(file,"unavailable: %s\n",strerror(errno));
			ipcbus_result_release(bus,&props);
			continue;
		}
		if(props.status<0)fprintf(file,"unavailable: %s\n",strerror(-props.status));
		else for(size_t j=0;j<ipcbus_view_count(props.value);j++){
			size_t length=0;
			const char*name=ipcbus_view_key_at(props.value,j,&length);
			if(name)property_print(file,name,length,ipcbus_view_at(props.value,j));
		}
		ipcbus_result_release(bus,&props);
	}
out:
	ipcbus_destroy(bus);
	path_list_free(&paths);
	if(fclose(file)<0&&!result)result=-errno;
	return result;
}

static __attribute__((noinline)) int collect_bus_properties(const char*directory,int dirfd,
	tar_writer*tar,manifest*log,budget*space,int timeout){
	static char path[PATH_MAX];
	char status[32];
	uint64_t cap=budget_cap(space,BUGREPORT_LIMIT),bytes=0;
	run_result result={0};
	int fd;
	if(!cap){
		space->truncated=true;
		manifest_add(log,"ipcbus-properties: skipped budget");
		return 0;
	}
	if((fd=bugreport_open_temp(dirfd,"ipcbus-properties.txt"))<0)return -1;
	if(run_function_stream(fd,property_worker,cap,timeout,&result)<0){close(fd);return -1;}
	if(budget_file(space,fd,cap,result.truncated,&bytes)<0){close(fd);return -1;}
	result_text(&result,status,sizeof(status));
	manifest_add(log,"ipcbus-properties: %s bytes=%llu truncated=%s",status,
		(unsigned long long)bytes,result.truncated?"yes":"no");
	if(close(fd)<0)return -1;
	if(temp_path(directory,"ipcbus-properties.txt",path,sizeof(path))<0)return -1;
	return tar_add_file(tar,"ipcbus-properties.txt",path)<0?-1:1;
}

typedef struct copy_job{
	int fd;
	const char*source;
	uint64_t limit;
}copy_job;

static int copy_worker(void*opaque){
	copy_job*job=opaque;
	char buffer[2048];
	uint64_t used=0;
	int fd=open(job->source,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return -errno;
	while(used<job->limit){
		size_t want=job->limit-used<sizeof(buffer)?(size_t)(job->limit-used):sizeof(buffer);
		ssize_t got=read(fd,buffer,want);
		if(got<0&&errno==EINTR)continue;
		if(got<0){close(fd);return -errno;}
		if(!got)break;
		if(full_write(job->fd,buffer,(size_t)got)<0){close(fd);return -errno;}
		used+=(uint64_t)got;
	}
	close(fd);
	return used==job->limit?1:0;
}

static __attribute__((noinline)) int copy_add_file(const char*directory,int dirfd,
	const char*name,const char*archive,const char*source,tar_writer*tar,manifest*log,
	budget*space,int timeout){
	static char path[PATH_MAX];
	char status[32];
	uint64_t cap=budget_cap(space,BUGREPORT_LIMIT),bytes=0;
	run_result result={0};
	int code,fd;
	if(!cap){
		space->truncated=true;
		manifest_add(log,"file %s: skipped budget",archive);
		return 0;
	}
	if((fd=bugreport_open_temp(dirfd,name))<0)return -1;
	copy_job job={.fd=fd,.source=source,.limit=cap};
	if(run_function(copy_worker,&job,cap,timeout,&result)<0){close(fd);return -1;}
	code=WIFEXITED(result.status)?WEXITSTATUS(result.status):0;
	if(code==1)result.truncated=true;
	if(budget_file(space,fd,cap,result.truncated,&bytes)<0){close(fd);return -1;}
	result_text(&result,status,sizeof(status));
	if(code>1)manifest_add(log,"file %s: unavailable: %s",archive,strerror(code));
	else manifest_add(log,"file %s: %s bytes=%llu truncated=%s",archive,status,
		(unsigned long long)bytes,result.truncated?"yes":"no");
	if(close(fd)<0)return -1;
	if(temp_path(directory,name,path,sizeof(path))<0)return -1;
	return tar_add_file(tar,archive,path)<0?-1:1;
}

static __attribute__((noinline)) int write_text(const char*directory,int dirfd,
	const char*name,const char*archive,tar_writer*tar,manifest*log,budget*space,
	const char*format,...){
	char text[512];
	static char path[PATH_MAX];
	uint64_t cap=budget_cap(space,BUGREPORT_LIMIT),bytes=0;
	va_list ap;
	int fd,length;
	if(!cap){
		space->truncated=true;
		manifest_add(log,"text %s: skipped budget",archive);
		return 0;
	}
	va_start(ap,format);
	length=vsnprintf(text,sizeof(text),format,ap);
	va_end(ap);
	if(length<0||(size_t)length>=sizeof(text))return -1;
	if((fd=bugreport_open_temp(dirfd,name))<0)return -1;
	bytes=(uint64_t)length<cap?(uint64_t)length:cap;
	if(full_write(fd,text,(size_t)bytes)<0){close(fd);return -1;}
	space->used+=bytes;
	if(bytes!=(uint64_t)length||space->used>=space->limit)space->truncated=true;
	manifest_add(log,"text %s: bytes=%llu truncated=%s",archive,
		(unsigned long long)bytes,bytes!=(uint64_t)length?"yes":"no");
	if(close(fd)<0)return -1;
	if(temp_path(directory,name,path,sizeof(path))<0)return -1;
	return tar_add_file(tar,archive,path)<0?-1:1;
}

static bool valid_pstore_name(const char*name){
	size_t length=strlen(name);
	if(!length||length>80||name[0]=='.')return false;
	for(size_t i=0;i<length;i++)
		if((unsigned char)name[i]<0x20||name[i]=='/')return false;
	return true;
}

typedef struct pstore_job{
	int dirfd;
	uint64_t limit;
}pstore_job;

static int pstore_worker(void*opaque){
	pstore_job*job=opaque;
	char entries[1024];
	int source,dest,length;
	uint64_t used=0;
	if((source=open("/sys/fs/pstore",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)
		return errno==ENOENT?0:-errno;
	if((dest=openat(job->dirfd,"pstore",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0){
		close(source);
		return -errno;
	}
	while((length=getdents64(source,entries,sizeof(entries)))>0)
		for(int offset=0;offset<length;){
			struct linux_dirent64*entry=(void*)(entries+offset);
			const char*name=entry->name;
			uint64_t cap;
			struct stat st;
			int in,out;
			if(entry->reclen<offsetof(struct linux_dirent64,name)+1||
			   offset+entry->reclen>length){close(dest);close(source);errno=EBADMSG;return -errno;}
			offset+=entry->reclen;
			if(!strcmp(name,".")||!strcmp(name,"..")||!valid_pstore_name(name))continue;
			if(used>=job->limit){close(dest);close(source);return 1;}
			if((in=openat(source,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)continue;
			if(fstat(in,&st)<0||!S_ISREG(st.st_mode)||st.st_size<0){close(in);continue;}
			cap=st.st_size<job->limit-used?(uint64_t)st.st_size:job->limit-used;
			if((out=bugreport_open_temp(dest,name))<0){
				int error=errno;
				close(in);close(dest);close(source);
				return -error;
			}
			for(uint64_t left=cap;left;){
				char buffer[512];
				size_t want=left<sizeof(buffer)?(size_t)left:sizeof(buffer);
				ssize_t got=read(in,buffer,want);
				if(got<0&&errno==EINTR)continue;
				if(got<=0)break;
				if(full_write(out,buffer,(size_t)got)<0){
					int error=errno;
					close(out);close(in);close(dest);close(source);
					return -error;
				}
				left-=(uint64_t)got;
				used+=(uint64_t)got;
			}
			close(out);
			close(in);
			if(cap<(uint64_t)st.st_size){close(dest);close(source);return 1;}
		}
	if(length<0){close(dest);close(source);return -errno;}
	close(dest);
	close(source);
	return 0;
}

static __attribute__((noinline)) int collect_pstore(const char*directory,int dirfd,
	tar_writer*tar,manifest*log,budget*space,int timeout){
	char entries[2048];
	static char path[PATH_MAX];
	struct stat st;
	run_result result={0};
	uint64_t bytes=0;
	size_t count=0;
	int pdir=-1,fd=-1,length,code=0;
	if(mkdirat(dirfd,"pstore",0700)<0)return -1;
	if(tar_add_directory(tar,"pstore")<0)return -1;
	if(budget_cap(space,BUGREPORT_LIMIT)){
		pstore_job job={.dirfd=dirfd,.limit=budget_cap(space,BUGREPORT_LIMIT)};
		if(run_function(pstore_worker,&job,job.limit,timeout,&result)<0)goto out;
		code=WIFEXITED(result.status)?WEXITSTATUS(result.status):0;
		if(code==1)result.truncated=true;
	}
	if((pdir=openat(dirfd,"pstore",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)goto out;
	while((length=getdents64(pdir,entries,sizeof(entries)))>0)
		for(int offset=0;offset<length;){
			struct linux_dirent64*entry=(void*)(entries+offset);
			const char*name=entry->name;
			uint64_t cap,size;
			if(entry->reclen<offsetof(struct linux_dirent64,name)+1||
			   offset+entry->reclen>length){errno=EBADMSG;goto out;}
			offset+=entry->reclen;
			if(!strcmp(name,".")||!strcmp(name,".."))continue;
			cap=budget_cap(space,BUGREPORT_LIMIT);
			if(!cap){space->truncated=true;continue;}
			if((fd=openat(pdir,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)continue;
			if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)){close(fd);fd=-1;continue;}
			if(budget_file(space,fd,cap,false,&size)<0){close(fd);fd=-1;goto out;}
			if(snprintf(path,sizeof(path),"pstore/%s",name)>=(int)sizeof(path)||
			   tar_add_stream(tar,path,fd,(size_t)size,st.st_mtime)<0){close(fd);fd=-1;goto out;}
			close(fd);
			fd=-1;
			bytes+=size;
			count++;
		}
	if(length<0)goto out;
	manifest_add(log,"pstore: entries=%zu bytes=%llu timeout=%s truncated=%s",count,
		(unsigned long long)bytes,result.timed_out?"yes":"no",
		result.truncated?"yes":"no");
	if(close(pdir)<0){pdir=-1;return -1;}
	pdir=-1;
	if(write_text(directory,dirfd,"pstore-status.txt","pstore/status.txt",tar,log,space,
	   "pstore entries: %zu\ntimeout: %s\ntruncated: %s\n",count,
	   result.timed_out?"yes":"no",result.truncated?"yes":"no")<0)return -1;
	return 0;
out:
	if(fd>=0)close(fd);
	if(pdir>=0)close(pdir);
	return -1;
}

static __attribute__((noinline)) int create_directory(char*directory){
	int fd;
	if(!mkdtemp(directory))return -1;
	if((fd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0){
		remove_tree(directory,true);
		return -1;
	}
	return fd;
}

static __attribute__((noinline)) int create_output(char**output,const char*requested,
	bugreport_output*out){
	if(!requested)return bugreport_create_default_output(output,out,true);
	if(!*requested){errno=EINVAL;return -1;}
	if(!(*output=strdup(requested)))return -1;
	if(bugreport_open_archive(requested,out)<0){
		free(*output);
		*output=NULL;
		return -1;
	}
	return out->fd;
}

static uint64_t manifest_reserve(uint64_t total){
	uint64_t reserve=total/8U;
	if(reserve>BUGREPORT_MANIFEST_LIMIT)reserve=BUGREPORT_MANIFEST_LIMIT;
	if(reserve<512U)reserve=512U;
	return reserve;
}

static int usage(void){
	return toolbox_print_help("bugreport")<0?1:0;
}

int bugreport_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{"max-size",required_argument,NULL,'m'},
		{"output",required_argument,NULL,'o'},
		{"timeout",required_argument,NULL,'t'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	static char*logctl[]={"/bin/logctl",NULL};
	static char*dmesg[]={"/bin/dmesg",NULL};
	static char*ps[]={"/bin/ps",NULL};
	static char*busctl[]={"/bin/busctl","--timeout","3000","list","/",NULL};
#ifdef CONFIG_SELFTEST
	static char*stream[]={"/bin/yes","stream",NULL};
#endif
	const char*requested=NULL;
	char directory[]="/tmp/bugreport.XXXXXX";
	static char path[PATH_MAX];
	char*output=NULL;
	unsigned long long total=BUGREPORT_TOTAL,timeout=BUGREPORT_TIMEOUT;
	struct utsname name;
	tar_writer tar={.fd=-1};
	manifest log={.fd=-1};
	bugreport_output output_handle={.fd=-1,.dirfd=-1};
	budget space={0};
	int option,dirfd=-1,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"hm:o:t:V",long_options,NULL))!=-1)switch(option){
		case 'h':return usage();
		case 'm':
			if(!parse_ull(optarg,&total,10)||total<BUGREPORT_MIN_TOTAL||
			   total>BUGREPORT_MAX_TOTAL){error_msg("invalid max size '%s'",optarg);return 1;}
			break;
		case 'o':requested=optarg;break;
		case 't':
			if(!parse_ull(optarg,&timeout,10)||!timeout||timeout>BUGREPORT_MAX_TIMEOUT){
				error_msg("invalid timeout '%s'",optarg);return 1;
			}
			break;
		case 'V':return toolbox_print_version("bugreport")<0?1:0;
		default:return 1;
	}
	if(optind!=argc){error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	if(geteuid()!=0){error_msg("permission denied: root is required");return 1;}
	if((dirfd=create_directory(directory))<0){perror_msg("create temporary directory");return 1;}
	if((tar.fd=create_output(&output,requested,&output_handle))<0){perror_msg(requested);goto out;}
	space.limit=total-manifest_reserve(total);
	if(manifest_open(dirfd,&log,manifest_reserve(total),total,(int)timeout)<0){
		perror_msg("create manifest");
		goto out;
	}
	if(uname(&name)<0)goto out;
	if(write_text(directory,dirfd,"version.txt","version.txt",&tar,&log,&space,
	   "AuxiliaryOS bugreport 1\n%s %s %s %s %s\n",name.sysname,name.nodename,
	   name.release,name.version,name.machine)<0)goto out;
	if(capture_add_file(directory,dirfd,"logd.txt",logctl,&tar,&log,&space,(int)timeout)<0)goto out;
	if(capture_add_file(directory,dirfd,"dmesg.txt",dmesg,&tar,&log,&space,(int)timeout)<0)goto out;
	if(capture_add_file(directory,dirfd,"ps.txt",ps,&tar,&log,&space,(int)timeout)<0)goto out;
	if(capture_add_file(directory,dirfd,"ipcbus.txt",busctl,&tar,&log,&space,(int)timeout)<0)goto out;
#ifdef CONFIG_SELFTEST
	if(getenv("BUGREPORT_TEST_STREAM")&&
	   capture_add_file(directory,dirfd,"stream.txt",stream,&tar,&log,&space,
		(int)timeout)<0)goto out;
#endif
	if(collect_bus_properties(directory,dirfd,&tar,&log,&space,(int)timeout)<0)goto out;
	if(copy_add_file(directory,dirfd,"mounts.txt","mounts.txt","/proc/self/mounts",
	   &tar,&log,&space,(int)timeout)<0)goto out;
	if(copy_add_file(directory,dirfd,"proc-version.txt","proc-version.txt","/proc/version",
	   &tar,&log,&space,(int)timeout)<0)goto out;
	if(copy_add_file(directory,dirfd,"cmdline.txt","cmdline.txt","/proc/cmdline",
	   &tar,&log,&space,(int)timeout)<0)goto out;
	if(collect_pstore(directory,dirfd,&tar,&log,&space,(int)timeout)<0)goto out;
	if(space.truncated)manifest_add(&log,"budget: truncated");
	if(manifest_close(&log)<0)goto out;
	if(temp_path(directory,"manifest.txt",path,sizeof(path))<0||
	   tar_add_file(&tar,"manifest.txt",path)<0)goto out;
	if(tar_finish(&tar)<0)goto out;
	tar.fd=-1;
	if(bugreport_close_output(&output_handle,false)<0)goto out;
	if(printf("%s\n",output)<0)goto out;
	status=0;
out:
	if(log.fd>=0)manifest_close(&log);
	if(tar.fd>=0){
		output_handle.fd=tar.fd;
		tar.fd=-1;
	}
	if(output_handle.fd>=0)bugreport_close_output(&output_handle,true);
	if(dirfd>=0)close(dirfd);
	remove_tree(directory,true);
	free(output);
	return status;
}
