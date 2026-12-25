/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>

const char*base_name(const char*path){
	const char*end;
	if(!path||!*path)return path?:"";
	end=path+strlen(path);
	while(end>path+1&&end[-1]=='/')end--;
	while(end>path&&end[-1]!='/')end--;
	return end;
}

void error_msg(const char*fmt,...){
	va_list va;
	char*msg=NULL;
	int n;
	va_start(va,fmt);
	n=(int)vasprintf(&msg,fmt,va);
	va_end(va);
	if(n<0||!msg)return;
	full_write(2,applet_name,strlen(applet_name));
	full_write(2,": ",2);
	full_write(2,msg,(size_t)n);
	full_write(2,"\n",1);
	free(msg);
}

void perror_msg(const char*path){
	int saved=errno;
	if(path)error_msg("%s: %s",path,strerror(saved));
	else error_msg("%s",strerror(saved));
}

int full_write_with_progress(int fd,const void*buf,size_t len,size_t*written){
	const char*p=buf;
	if(written)*written=0;
	while(len){
		ssize_t n=write(fd,p,len);
		if(n<0){
			if(errno==EINTR)continue;
			return -1;
		}
		if(n==0){errno=EIO;return -1;}
		if(written)*written+=(size_t)n;
		p+=n;
		len-=(size_t)n;
	}
	return 0;
}

int full_write(int fd,const void*buf,size_t len){
	return full_write_with_progress(fd,buf,len,NULL);
}

int copy_fd(int in,int out){
	char buf[2048];
	for(;;){
		ssize_t n=read(in,buf,sizeof(buf));
		if(n==0)return 0;
		if(n<0){
			if(errno==EINTR)continue;
			return -1;
		}
		if(full_write(out,buf,(size_t)n)<0)return -1;
	}
}

/* One task-table bus per process: tail asks again every interval. */
static int task_bus=-1;
static size_t task_bus_capacity;
static pid_t task_bus_owner;

static void task_bus_drop(void){
	if(task_bus>=0)close(task_bus);
	task_bus=-1;
	task_bus_capacity=0;
}

static int task_bus_get(size_t capacity){
	pid_t self=getpid();
	size_t want;
	uint32_t pool;
	if(task_bus>=0&&task_bus_owner!=self)task_bus_drop();
	if(task_bus>=0&&capacity<=task_bus_capacity)return task_bus;
	task_bus_drop();
	if(capacity<128)capacity=128;
	if(capacity>65536)capacity=65536;
	want=capacity*192+4096;
	for(pool=IPCBUS_POOL_MIN;pool<want&&pool<IPCBUS_POOL_MAX;pool<<=1);
	if((task_bus=ipcbus_create_ex(IPCBUS_CLOEXEC,pool))<0)return -1;
	task_bus_capacity=capacity;
	task_bus_owner=self;
	return task_bus;
}

int toolbox_task_list(toolbox_task_info*tasks,size_t capacity){
	ipcbus_result result;
	ipcbus_view rows,row;
	size_t count,total=0;
	int bus,r,value;
	if((bus=task_bus_get(capacity))<0)return -1;
	if(ipcbus_call_method(bus,"/kernel/task","List",NULL,&result)<0){
		task_bus_drop();
		return -1;
	}
	/* a count over IPCBUS_LIST_PAGE_MAX comes back as a positive status */
	if(result.status<0||(result.flags&IPCBUS_MSGF_ERROR)){
		errno=result.status<0?-result.status:EIO;
		r=-1;
		goto done;
	}
	rows=ipcbus_view_get(result.value,"tasks");
	count=ipcbus_view_count(rows);
	if(count>INT_MAX){errno=EOVERFLOW;r=-1;goto done;}
	for(size_t i=0;i<count;i++){
		row=ipcbus_view_at(rows,i);
		if(tasks&&total<capacity){
			toolbox_task_info*t=&tasks[total];
			const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
			int64_t state=0,flags=0;
			memzero(t,sizeof(*t));
			(void)ipcbus_view_int(ipcbus_view_get(row,"pid"),&t->pid);
			(void)ipcbus_view_int(ipcbus_view_get(row,"ppid"),&t->ppid);
			(void)ipcbus_view_int(ipcbus_view_get(row,"pgid"),&t->pgid);
			(void)ipcbus_view_int(ipcbus_view_get(row,"sid"),&t->sid);
			(void)ipcbus_view_int(ipcbus_view_get(row,"state"),&state);
			(void)ipcbus_view_int(ipcbus_view_get(row,"flags"),&flags);
			t->state=(int32_t)state,t->flags=(int32_t)flags;
			if(name)strlcpy(t->name,name,sizeof(t->name));
		}
		total++;
	}
	r=(int)total;
done:
	value=errno;
	ipcbus_result_release(bus,&result);
	errno=value;
	return r;
}

/*
 * The whole process table, to free. The capacity sizes the reply buffer too,
 * so a table that is much larger fails the call and one a little larger is
 * only counted: both are read again with more room.
 */
int toolbox_task_snapshot(toolbox_task_info**result){
	toolbox_task_info*tasks=NULL;
	for(size_t capacity=128;;){
		toolbox_task_info*more=realloc(tasks,capacity*sizeof(*tasks));
		if(!more){free(tasks);return -1;}
		tasks=more;
		int count=toolbox_task_list(tasks,capacity);
		if(count>=0&&(size_t)count<=capacity){*result=tasks;return count;}
		if(count<0&&capacity>=65536U){free(tasks);return -1;}
		capacity=count<0?capacity*4U:(size_t)count+32U;
	}
}

char*read_all(const char*path,size_t*len){
	int fd=!path||!strcmp(path,"-")?0:open(path,O_RDONLY);
	char*buf=NULL;
	size_t cap=0,used=0;
	if(fd<0)return NULL;
	for(;;){
		ssize_t got;
		if(used+4097>cap){
			char*next;
			cap=cap?cap*2:4096;
			if(cap<used+4097)cap=used+4097;
			next=realloc(buf,cap);
			if(!next){errno=ENOMEM;free(buf);buf=NULL;break;}
			buf=next;
		}
		got=read(fd,buf+used,cap-used-1);
		if(got<0&&errno==EINTR)continue;
		if(got<0){free(buf);buf=NULL;break;}
		if(got==0)break;
		used+=(size_t)got;
	}
	if(fd!=0)close(fd);
	if(!buf)return NULL;
	buf[used]=0;
	if(len)*len=used;
	return buf;
}

char*read_link_alloc(const char*path){
	return read_link_at(AT_FDCWD,path);
}

char*read_link_at(int dir,const char*path){
	size_t capacity=256;
	char*target=NULL;
	for(;;){
		char*next=realloc(target,capacity+1);
		ssize_t length;
		if(!next){free(target);return NULL;}
		target=next;
		length=readlinkat(dir,path,target,capacity);
		if(length<0){free(target);return NULL;}
		if((size_t)length<capacity){target[length]=0;return target;}
		if(capacity>=65536){free(target);errno=ENAMETOOLONG;return NULL;}
		capacity*=2;
	}
}

char*lookup_account_name(const char*path,unsigned id){
	char*data=read_all(path,NULL);
	if(!data)return NULL;
	for(char*line=data;*line;){
		char*end=strchr(line,'\n'),*cursor=line,*name=line;
		if(end)*end=0;
		for(unsigned at=0;at<2&&cursor;at++){
			cursor=strchr(cursor,':');if(cursor)cursor++;
		}
		if(cursor){
			char*stop=strchr(cursor,':');
			unsigned long long value;
			if(stop)*stop=0;
			if(parse_ull(cursor,&value,10)&&value==id){
				char*colon=strchr(name,':');
				if(colon)*colon=0;
				char*result=strdup(name);free(data);return result;
			}
		}
		if(!end)break;
		line=end+1;
	}
	free(data);return NULL;
}

bool parse_ll(const char*value,long long*out){
	char*end;
	long long n;
	if(!value||!*value)return false;
	errno=0;
	n=strtoll(value,&end,10);
	if(errno||*end)return false;
	if(out)*out=n;
	return true;
}

bool parse_ull(const char*value,unsigned long long*out,int base){
	char*end;
	unsigned long long n;
	if(!value||*value<'0'||*value>'9')return false;
	errno=0;
	n=strtoull(value,&end,base);
	if(errno||*end)return false;
	if(out)*out=n;
	return true;
}

bool option_end(const char*arg){
	return arg&&!strcmp(arg,"--");
}

int join_path(char*out,size_t size,const char*dir,const char*name){
	int n;
	if(!strcmp(dir,"/"))n=(int)snprintf(out,size,"/%s",name);
	else n=(int)snprintf(out,size,"%s/%s",dir,name);
	if(n<0||(size_t)n>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int destination_path(char*out,size_t size,const char*src,const char*dst){
	struct stat st;
	if(stat(dst,&st)==0&&S_ISDIR(st.st_mode)){
		char name[2048];
		const char*start=src;
		const char*end=src+strlen(src);
		size_t len;
		while(end>src+1&&end[-1]=='/')end--;
		start=end;
		while(start>src&&start[-1]!='/')start--;
		len=(size_t)(end-start);
		if(!len||len>=sizeof(name)){errno=EINVAL;return -1;}
		memcpy(name,start,len);
		name[len]=0;
		return join_path(out,size,dst,name);
	}
	if(strlen(dst)+1>size){errno=ENAMETOOLONG;return -1;}
	strlcpy(out,dst,size);
	return 0;
}

const char*env_get(char*const envp[],const char*name){
	size_t i,n=strlen(name);
	if(!envp)return NULL;
	for(i=0;envp[i];i++)
		if(!strncmp(envp[i],name,n)&&envp[i][n]=='=')return envp[i]+n+1;
	return NULL;
}

int execvpe_env(const char*file,char*const argv[],char*const envp[]){
	char path[2048];
	const char*p,*end;
	if(strchr(file,'/'))return execve(file,argv,envp);
	p=env_get(envp,"PATH");
	if(!p)p="/bin:/sbin";
	for(;;){
		size_t n;
		end=strchrnul(p,':');
		n=(size_t)(end-p);
		if(n==0){p=".";n=1;}
		if(n+strlen(file)+2<=sizeof(path)){
			memcpy(path,p,n);
			path[n]='/';
			strlcpy(path+n+1,file,sizeof(path)-n-1);
			execve(path,argv,envp);
			if(errno!=ENOENT&&errno!=ENOTDIR)return -1;
		}
		if(!*end)break;
		p=end+1;
	}
	errno=ENOENT;
	return -1;
}
