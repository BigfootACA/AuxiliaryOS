/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/pidfd.h>
#include<time.h>
#include<unistd.h>
#include<ipcbus.h>
#include<task-role.h>

#define SYSTEM_MONITOR_DIRECTORY_BUFFER 4096U
/* MemTotal, MemFree and MemAvailable lead the file. */
#define SYSTEM_MONITOR_MEMINFO_BUFFER 1024U
#define SYSTEM_MONITOR_STAT_BUFFER 1024U
#if PAGE_SIZE_BITS<10
#error "system-monitor requires a page size of at least 1 KiB"
#endif
#define SYSTEM_MONITOR_PAGE_KIB (1U<<(PAGE_SIZE_BITS-10))

typedef struct system_monitor_dirent64 system_monitor_dirent64;

struct system_monitor_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
};

static int system_monitor_proc_now(void*opaque,uint64_t*milliseconds){
	struct timespec now;
	(void)opaque;
	if(!milliseconds){errno=EINVAL;return -1;}
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return -1;
	if(now.tv_sec<0||now.tv_nsec<0||now.tv_nsec>=1000000000){errno=EIO;return -1;}
	if((uint64_t)now.tv_sec>(UINT64_MAX-(uint64_t)now.tv_nsec/1000000)/1000){
		errno=EOVERFLOW;
		return -1;
	}
	*milliseconds=(uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
	return 0;
}

static int system_monitor_read_file(
	const char*path,char*buffer,size_t capacity,size_t*length
){
	size_t used=0;
	int fd,saved=0,result=0;
	if(!path||!buffer||capacity<2){errno=EINVAL;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	while(used<capacity-1){
		ssize_t count=read(fd,buffer+used,capacity-1-used);
		if(count<0){
			if(errno==EINTR)continue;
			saved=errno,result=-1;
			break;
		}
		if(!count)break;
		used+=(size_t)count;
	}
	buffer[used]='\0';
	if(close(fd)<0&&result==0)saved=errno,result=-1;
	if(length)*length=used;
	if(result<0)errno=saved;
	return result;
}

static int system_monitor_process_path(
	char*path,size_t capacity,pid_t pid,const char*file
){
	int length;
	if(pid<=0||!file){errno=EINVAL;return -1;}
	length=snprintf(path,capacity,"/proc/%d/%s",(int)pid,file);
	if(length<0||(size_t)length>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static bool system_monitor_parse_pid(const char*name,pid_t*pid){
	uint64_t value=0;
	if(!name||!name[0]||name[0]=='0')return false;
	for(const char*character=name;*character;character++){
		unsigned digit;
		if(*character<'0'||*character>'9')return false;
		digit=(unsigned)(*character-'0');
		if(value>((uint64_t)INT_MAX-digit)/10)return false;
		value=value*10+digit;
	}
	if(!value)return false;
	if(pid)*pid=(pid_t)value;
	return true;
}

static int system_monitor_parse_stat(
	const char*text,system_monitor_process*process
){
	const char*open,*close,*cursor;
	long long value=0,rss_pages=0;
	uint64_t user_ticks=0,system_ticks=0;
	char*end;
	long pid;
	if(!text||!process){errno=EINVAL;return -1;}
	errno=0;
	pid=strtol(text,&end,10);
	if(errno||pid<=0||pid>INT_MAX||end==text||*end!=' '||end[1]!='('){
		errno=EPROTO;return -1;
	}
	open=end+1,close=strrchr(open,')');
	if(!close||close[1]!=' '||!close[2]||close[3]!=' '){errno=EPROTO;return -1;}
	memset(process,0,sizeof(*process));
	process->identity.pid=(pid_t)pid;
	{
		size_t length=(size_t)(close-open-1);
		if(length>=sizeof(process->identity.name))length=sizeof(process->identity.name)-1;
		memcpy(process->identity.name,open+1,length);
		process->identity.name[length]='\0';
	}
	process->state=close[2],cursor=close+4;
	for(unsigned field=4;field<=24;field++){
		while(*cursor==' ')cursor++;
		if(!*cursor){errno=EPROTO;return -1;}
		errno=0;
		value=strtoll(cursor,&end,10);
		if(errno||end==cursor||(*end&&*end!=' '&&*end!='\n')){
			errno=EPROTO;return -1;
		}
		switch(field){
			case 4:
				if(value<0||value>INT_MAX){errno=EPROTO;return -1;}
				process->ppid=(pid_t)value;break;
			case 14:user_ticks=value<0?0:(uint64_t)value;break;
			case 15:system_ticks=value<0?0:(uint64_t)value;break;
			case 22:process->identity.start_ticks=value<0?0:(uint64_t)value;break;
			case 24:rss_pages=value;break;
			default:break;
		}
		cursor=end;
	}
	process->identity.runtime_ticks=UINT64_MAX-user_ticks<system_ticks?
		UINT64_MAX:user_ticks+system_ticks;
	if(rss_pages>0){
		uint64_t pages=(uint64_t)rss_pages;
		process->rss_kib=pages>UINT64_MAX/SYSTEM_MONITOR_PAGE_KIB?
			UINT64_MAX:pages*SYSTEM_MONITOR_PAGE_KIB;
	}
	return 0;
}

static __attribute__((noinline)) int system_monitor_read_proc_stat(
	pid_t pid,system_monitor_process*process
){
	char path[64],text[SYSTEM_MONITOR_STAT_BUFFER];
	int fd;
	ssize_t length;
	if(system_monitor_process_path(path,sizeof(path),pid,"stat")<0)return -1;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	length=read(fd,text,sizeof(text)-1);
	close(fd);
	if(length<=0){errno=ESRCH;return -1;}
	text[length]=0;
	return system_monitor_parse_stat(text,process);
}

static int system_monitor_read_stat_bus(int bus,pid_t pid,system_monitor_process*process){
	ipcbus_result reply={0};
	char path[64],name[64];
	int64_t value,pid_value,ppid,start_ns=0,runtime_ns=0,rss_bytes=0;
	char state_char='?';
	if(pid<=0||!process){errno=EINVAL;return -1;}
	if(task_lookup_path_bus(bus,pid,path,sizeof(path))<0){
		if(errno==ESRCH)return system_monitor_read_proc_stat(pid,process);
		return -1;
	}
	if(ipcbus_read_property(bus,path,"Identity",&reply)<0)return -1;
	if(!ipcbus_view_int(ipcbus_view_get(reply.value,"pid"),&pid_value)||
		!ipcbus_view_int(ipcbus_view_get(reply.value,"ppid"),&ppid)||
		!ipcbus_view_int(ipcbus_view_get(reply.value,"start_ns"),&start_ns)){
		ipcbus_result_release(bus,&reply);errno=EPROTO;return -1;
	}
	ipcbus_result_release(bus,&reply);
	if(pid_value<=0||pid_value>INT_MAX||ppid<0||ppid>INT_MAX){
		errno=EPROTO;return -1;
	}
	if(ipcbus_read_property(bus,path,"Comm",&reply)<0)return -1;
	const char*comm_name=ipcbus_view_string(reply.value,NULL);
	if(!comm_name){
		ipcbus_result_release(bus,&reply);errno=EPROTO;return -1;
	}
	strlcpy(name,comm_name,sizeof(name));
	ipcbus_result_release(bus,&reply);
	if(ipcbus_read_property(bus,path,"State",&reply)<0)return -1;
	const char*state_name=ipcbus_view_string(
		ipcbus_view_get(reply.value,"state"),NULL);
	if(!state_name){
		ipcbus_result_release(bus,&reply);errno=EPROTO;return -1;
	}
	if(!strcmp(state_name,"running")||!strcmp(state_name,"ready"))state_char='R';
	else if(!strcmp(state_name,"sleeping"))state_char='S';
	else if(!strcmp(state_name,"uninterruptible"))state_char='D';
	else if(!strcmp(state_name,"stopped"))state_char='T';
	else if(!strcmp(state_name,"zombie"))state_char='Z';
	else if(!strcmp(state_name,"dead"))state_char='X';
	else if(!strcmp(state_name,"new"))state_char='I';
	ipcbus_result_release(bus,&reply);
	if(ipcbus_read_property(bus,path,"Accounting",&reply)<0)return -1;
	if(!ipcbus_view_int(ipcbus_view_get(reply.value,"runtime_ns"),&runtime_ns)||
		!ipcbus_view_int(ipcbus_view_get(reply.value,"rss_bytes"),&rss_bytes)){
		ipcbus_result_release(bus,&reply);errno=EPROTO;return -1;
	}
	ipcbus_result_release(bus,&reply);
	value=rss_bytes<0?0:rss_bytes/(int64_t)(SYSTEM_MONITOR_PAGE_KIB*1024U);
	if(value<0)value=0;
	memset(process,0,sizeof(*process));
	process->identity.pid=(pid_t)pid_value;
	process->identity.start_ticks=start_ns<0?0:(uint64_t)start_ns/10000000ULL;
	process->identity.runtime_ticks=runtime_ns<0?0:(uint64_t)runtime_ns/10000000ULL;
	process->ppid=(pid_t)ppid;
	process->state=state_char;
	strlcpy(process->identity.name,name,sizeof(process->identity.name));
	process->rss_kib=value<0?0:(uint64_t)value;
	return 0;
}

static int system_monitor_read_stat(pid_t pid,system_monitor_process*process){
	int bus=ipcbus_create();
	int result;
	if(bus<0)return -1;
	result=system_monitor_read_stat_bus(bus,pid,process);
	ipcbus_destroy(bus);
	return result;
}

static void system_monitor_read_command(void*opaque,system_monitor_process*process){
	char path[64];
	size_t length=0;
	(void)opaque;
	if(system_monitor_process_path(
		path,sizeof(path),process->identity.pid,"cmdline"
	)<0||system_monitor_read_file(
		path,process->command,sizeof(process->command),&length
	)<0)length=0;
	for(size_t index=0;index<length;index++)
		if(!process->command[index])process->command[index]=' ';
	while(length&&process->command[length-1]==' ')length--;
	process->command[length]='\0';
	if(!length)strlcpy(
		process->command,process->identity.name,sizeof(process->command)
	);
}

/* One "Name: value kB" line of /proc/meminfo, or 0 when the file has none. */
static uint64_t system_monitor_meminfo_field(const char*text,const char*name){
	size_t length=strlen(name);
	const char*line=text;
	while(line&&*line){
		if(!strncmp(line,name,length)&&line[length]==':')
			return strtoull(line+length+1,NULL,10);
		if((line=strchr(line,'\n')))line++;
	}
	return 0;
}

/*
 * The whole file is read at once and searched: stdio and a sscanf per line
 * cost more than every process's stat file together.
 */
static int system_monitor_read_meminfo(system_monitor_snapshot*snapshot){
	char text[SYSTEM_MONITOR_MEMINFO_BUFFER];
	if(system_monitor_read_file("/proc/meminfo",text,sizeof(text),NULL)<0)return -1;
	snapshot->memory_total_kib=system_monitor_meminfo_field(text,"MemTotal");
	snapshot->memory_available_kib=system_monitor_meminfo_field(text,"MemAvailable");
	if(!snapshot->memory_available_kib)
		snapshot->memory_available_kib=system_monitor_meminfo_field(text,"MemFree");
	if(!snapshot->memory_total_kib){errno=EPROTO;return -1;}
	if(snapshot->memory_available_kib>snapshot->memory_total_kib)
		snapshot->memory_available_kib=snapshot->memory_total_kib;
	return 0;
}

static unsigned system_monitor_read_cpu_count(void){
	char line[256];
	FILE*file;
	unsigned count=0;
	if(!(file=fopen("/proc/cpuinfo","r")))return 1;
	while(fgets(line,sizeof(line),file))
		if(!strncmp(line,"processor",9)&&strchr(line,':'))count++;
	(void)fclose(file);
	return count?:1;
}

/* The processors do not change while the monitor runs; count them once. */
static unsigned system_monitor_cpu_count(void){
	static unsigned count;
	if(!count)count=system_monitor_read_cpu_count();
	return count;
}

static bool system_monitor_decimal_milli(
	const char*text,uint32_t*value,const char**after
){
	uint64_t integer=0,fraction=0,scale=100;
	const char*cursor=text;
	if(!cursor||!isdigit((unsigned char)*cursor))return false;
	while(isdigit((unsigned char)*cursor)){
		unsigned digit=(unsigned)(*cursor++-'0');
		if(integer>(UINT32_MAX/1000U-digit)/10U)integer=UINT32_MAX/1000U;
		else integer=integer*10U+digit;
	}
	if(*cursor=='.'){
		cursor++;
		while(scale&&isdigit((unsigned char)*cursor)){
			fraction+=(uint64_t)(*cursor++-'0')*scale;
			scale/=10;
		}
		while(isdigit((unsigned char)*cursor))cursor++;
	}
	if(integer>UINT32_MAX/1000U)*value=UINT32_MAX;
	else{
		uint64_t result=integer*1000U+fraction;
		*value=result>UINT32_MAX?UINT32_MAX:(uint32_t)result;
	}
	if(after)*after=cursor;
	return true;
}

static void system_monitor_read_uptime(system_monitor_snapshot*snapshot){
	char text[128];
	char*after;
	uint64_t seconds,fraction=0,scale=100;
	if(system_monitor_read_file("/proc/uptime",text,sizeof(text),NULL)<0)return;
	errno=0;
	seconds=strtoull(text,&after,10);
	if(errno||after==text)return;
	if(*after=='.'){
		after++;
		while(scale&&isdigit((unsigned char)*after)){
			fraction+=(uint64_t)(*after++-'0')*scale;
			scale/=10;
		}
	}
	if(seconds>(UINT64_MAX-fraction)/1000U)snapshot->uptime_ms=UINT64_MAX;
	else snapshot->uptime_ms=seconds*1000U+fraction;
}

static void system_monitor_read_load(system_monitor_snapshot*snapshot){
	char text[256];
	const char*cursor;
	if(system_monitor_read_file("/proc/loadavg",text,sizeof(text),NULL)<0)return;
	cursor=text;
	for(unsigned index=0;index<3;index++){
		while(*cursor==' '||*cursor=='\t')cursor++;
		if(!system_monitor_decimal_milli(cursor,&snapshot->load_milli[index],&cursor))return;
	}
	snapshot->load_valid=true;
}

static void system_monitor_read_cpu_ticks(system_monitor_snapshot*snapshot){
	char text[512];
	unsigned long long values[10]={0};
	int count;
	uint64_t total=0,idle;
	if(system_monitor_read_file("/proc/stat",text,sizeof(text),NULL)<0)return;
	count=sscanf(
		text,"cpu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
		&values[0],&values[1],&values[2],&values[3],&values[4],
		&values[5],&values[6],&values[7],&values[8],&values[9]
	);
	if(count<4)return;
	for(int index=0;index<count&&index<8;index++){
		if(UINT64_MAX-total<values[index])return;
		total+=values[index];
	}
	idle=values[3];
	if(count>4){
		if(UINT64_MAX-idle<values[4])return;
		idle+=values[4];
	}
	if(idle>total)return;
	snapshot->cpu_total_ticks=total;
	snapshot->cpu_busy_ticks=total-idle;
	snapshot->cpu_ticks_valid=true;
}

static int system_monitor_read_processes(system_monitor_snapshot*snapshot){
	uint8_t*buffer;
	int fd,bus,saved=0,result=0;
	if(!(buffer=malloc(SYSTEM_MONITOR_DIRECTORY_BUFFER)))return -1;
	if((bus=ipcbus_create())<0){free(buffer);return -1;}
	if((fd=open("/proc",O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0){
		int error=errno;
		ipcbus_destroy(bus);free(buffer),errno=error;
		return -1;
	}
	for(;;){
		ssize_t length=getdents64(fd,buffer,SYSTEM_MONITOR_DIRECTORY_BUFFER);
		size_t offset=0;
		if(length<0){
			if(errno==EINTR)continue;
			saved=errno,result=-1;
			break;
		}
		if(!length)break;
		while(offset<(size_t)length){
			const size_t minimum=offsetof(system_monitor_dirent64,name)+1;
			system_monitor_dirent64*entry=(void*)(buffer+offset);
			size_t remaining=(size_t)length-offset,name_capacity;
			pid_t pid;
			if(remaining<minimum||entry->record_length<minimum||
				entry->record_length>remaining){saved=EIO,result=-1;goto out;}
			name_capacity=entry->record_length-
				offsetof(system_monitor_dirent64,name);
			if(!memchr(entry->name,'\0',name_capacity)){
				saved=EIO,result=-1;
				goto out;
			}
			offset+=entry->record_length;
			if(!system_monitor_parse_pid(entry->name,&pid))continue;
			if(snapshot->process_count==SIZE_MAX){saved=EOVERFLOW,result=-1;goto out;}
			if(system_monitor_snapshot_reserve(
				snapshot,snapshot->process_count+1U
			)<0){saved=errno,result=-1;goto out;}
			if(system_monitor_read_stat_bus(
				bus,pid,&snapshot->processes[snapshot->process_count]
			)<0)continue;
			if(snapshot->processes[snapshot->process_count].state=='R')
				snapshot->runnable++;
			snapshot->process_count++;
		}
	}
out:
	if(close(fd)<0&&result==0)saved=errno,result=-1;
	ipcbus_destroy(bus);
	free(buffer);
	if(result<0)errno=saved;
	return result;
}

static int system_monitor_proc_snapshot(
	void*opaque,system_monitor_snapshot*snapshot
){
	(void)opaque;
	if(!snapshot){errno=EINVAL;return -1;}
	system_monitor_snapshot_reset(snapshot);
	if(system_monitor_proc_now(NULL,&snapshot->captured_ms)<0||
		system_monitor_read_meminfo(snapshot)<0)return -1;
	snapshot->self_pid=getpid();
	snapshot->cpu_count=system_monitor_cpu_count();
	system_monitor_read_uptime(snapshot);
	if(!snapshot->uptime_ms)snapshot->uptime_ms=snapshot->captured_ms;
	system_monitor_read_load(snapshot);
	system_monitor_read_cpu_ticks(snapshot);
	return system_monitor_read_processes(snapshot);
}

static int system_monitor_proc_identity(
	void*opaque,pid_t pid,system_monitor_identity*identity
){
	system_monitor_process process;
	(void)opaque;
	if(!identity){errno=EINVAL;return -1;}
	if(system_monitor_read_stat(pid,&process)<0)return -1;
	*identity=process.identity;
	return 0;
}

static int system_monitor_proc_signal(
	void*opaque,const system_monitor_identity*identity,int signal_number
){
	system_monitor_process process;
	int descriptor,result=-1,saved;
	(void)opaque;
	if(!identity){errno=EINVAL;return -1;}
	/* The descriptor holds one process; what is read after it says which one. */
	if((descriptor=pidfd_open(identity->pid,0))<0)return -1;
	if(!system_monitor_read_stat(identity->pid,&process)){
		if(process.identity.start_ticks!=identity->start_ticks)errno=EAGAIN;
		else result=pidfd_send_signal(descriptor,signal_number,NULL,0);
	}
	saved=errno,close(descriptor),errno=saved;
	return result;
}

const system_monitor_backend_ops system_monitor_proc_backend={
	.snapshot=system_monitor_proc_snapshot,
	.command=system_monitor_read_command,
	.identity=system_monitor_proc_identity,
	.send_signal=system_monitor_proc_signal,
	.now_ms=system_monitor_proc_now,
};
