/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"logd.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/random.h>
#include<cJSON.h>

uint64_t logd_now(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000000+(uint64_t)ts.tv_nsec/1000;
}

void logd_init(logd*d){
	memset(d,0,sizeof(*d));
	d->next=1,d->epoch=logd_now();
	d->bus=d->writes=d->channel=d->console=d->kmsg=d->file=d->syslog=-1;
	d->security_sub=d->security_file=-1;
	d->level=AUX_LOG_VERBOSE,d->console_level=AUX_LOG_WARN;
	d->max_size=LOGD_FILE_SIZE,d->max_age=LOGD_MAX_AGE;
	d->security_path="/data/log/security/events.jsonl";
}

static int security_mkdir(void)
{
	struct stat st;
	if (mkdir("/data/log", 0700) < 0 && errno != EEXIST) return -1;
	if (lstat("/data/log", &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid || (st.st_mode & 0022)) return -1;
	if (mkdir("/data/log/security", 0700) < 0 && errno != EEXIST) return -1;
	if (lstat("/data/log/security", &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid || (st.st_mode & 0077)) return -1;
	return 0;
}

static bool security_resume_line(logd*d,char*line)
{
	cJSON*object=cJSON_Parse(line);
	cJSON*boot=object?cJSON_GetObjectItemCaseSensitive(object,"boot"):NULL;
	cJSON*seq=object?cJSON_GetObjectItemCaseSensitive(object,"seq"):NULL;
	bool found=cJSON_IsString(boot)&&!strcmp(boot->valuestring,d->boot)&&cJSON_IsNumber(seq)&&
		seq->valuedouble>0&&seq->valuedouble<9007199254740992.0;
	if(found)d->security_seq=(uint64_t)seq->valuedouble;
	cJSON_Delete(object);
	return found;
}

static int security_resume(logd*d)
{
	struct stat st;
	char rotated[128];
	int fd=open(d->security_path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
	if(fd<0&&errno==ENOENT){
		if(snprintf(rotated,sizeof(rotated),"%s.1",d->security_path)>=(int)sizeof(rotated))return -1;
		fd=open(rotated,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
		if(fd<0&&errno==ENOENT)return 0;
	}
	if(fd<0)return -1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_uid||(st.st_mode&0077)){
		close(fd);return -1;
	}
	size_t capacity=st.st_size>16384?16384:(size_t)st.st_size;
	char*buffer=malloc(capacity+1);
	if(!buffer){close(fd);return -1;}
	size_t start=capacity,scan=capacity,end=capacity;
	buffer[capacity]=0;
	while(start){
		off_t position=st.st_size-(off_t)(capacity-start);
		size_t amount=(size_t)(position%512);
		if(!amount)amount=512;
		if(amount>start)amount=start;
		start-=amount;
		ssize_t size=pread(fd,buffer+start,amount,position-(off_t)amount);
		if(size!=(ssize_t)amount){close(fd);free(buffer);return -1;}
		while(scan>start){
			if(buffer[--scan]!='\n')continue;
			if(end<capacity){
				buffer[end]=0;
				if(security_resume_line(d,buffer+scan+1))goto done;
			}
			end=scan;
		}
	}
	if(st.st_size==(off_t)capacity&&end<capacity){
		buffer[end]=0;
		(void)security_resume_line(d,buffer);
	}
done:
	close(fd);free(buffer);return 0;
}

bool logd_security_storage(logd*d)
{
	struct stat st;
	struct statfs fs;
	if(stat("/data",&st)<0||st.st_uid||(st.st_mode&0022)||
		statfs("/data",&fs)<0||fs.f_type!=0xef53||(fs.f_flags&ST_RDONLY)){
		logd_security_close(d);
		d->security_device=0;
		return false;
	}
	if(d->security_device!=st.st_dev){
		logd_security_close(d);
		d->security_seq=0;
		if(security_mkdir()<0||security_resume(d)<0)return false;
		d->security_device=st.st_dev;
	}
	return true;
}

static int security_write(logd*d,const char*text,size_t length)
{
	char rotated[128];
	struct stat st;
	if(!logd_security_storage(d)||security_mkdir()<0)return -1;
	if(d->security_file<0){
		d->security_file=open(d->security_path,O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
		if(d->security_file<0)return -1;
		if(fstat(d->security_file,&st)<0||!S_ISREG(st.st_mode)||st.st_uid||(st.st_mode&0077)){
			close(d->security_file);d->security_file=-1;return -1;
		}
		d->security_size=st.st_size;
	}
	if(d->security_size+length>LOGD_FILE_SIZE){
		if (logd_security_sync(d) < 0)
			return -1;
		close(d->security_file);d->security_file=-1;
		if(snprintf(rotated,sizeof(rotated),"%s.1",d->security_path)>=(int)sizeof(rotated)||rename(d->security_path,rotated)<0)return -1;
		d->security_file=open(d->security_path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
		if(d->security_file<0)return -1;
		d->security_size=0;
	}
	off_t previous=d->security_size;
	ssize_t written=write(d->security_file,text,length);
	if(written>0)d->security_size+=(size_t)written;
	if(written!=(ssize_t)length){
		(void)ftruncate(d->security_file,previous);
		close(d->security_file);d->security_file=-1;return -1;
	}
	d->security_dirty = true;
	return 0;
}

static void security_json_string(cJSON*object,const char*key,ipcbus_view value)
{
	const char*text=ipcbus_view_string(value,NULL);
	if(text)cJSON_AddStringToObject(object,key,text);
}

int logd_security_event(logd*d,ipcbus_view value,uint64_t lost)
{
	cJSON*object=cJSON_CreateObject();
	if(!object)return -1;
	if(lost){cJSON_AddStringToObject(object,"type","LOST");cJSON_AddNumberToObject(object,"lost",lost);}
	else{
		static const char*const strings[]={"type","comm","exe","scontext","tcontext","tclass","perms","object","arch"};
		static const char *const numbers[] = {"seq", "time_ns", "count", "first_ns", "last_ns",
			"pid", "tgid", "uid", "euid", "cap", "result", "syscall_nr"};
		static const char*const bools[]={"permissive","kmsg"};
		for(size_t i=0;i<ARRAY_SIZE(strings);i++)security_json_string(object,strings[i],ipcbus_view_get(value,strings[i]));
		for(size_t i=0;i<ARRAY_SIZE(numbers);i++){
			int64_t number;
			if(ipcbus_view_int(ipcbus_view_get(value,numbers[i]),&number))cJSON_AddNumberToObject(object,numbers[i],number);
		}
		for(size_t i=0;i<ARRAY_SIZE(bools);i++){
			bool flag;
			if(ipcbus_view_bool(ipcbus_view_get(value,bools[i]),&flag))cJSON_AddBoolToObject(object,bools[i],flag);
		}
	}
	cJSON_AddStringToObject(object,"boot",d->boot);
	char*text=cJSON_PrintUnformatted(object);
	cJSON_Delete(object);
	if(!text)return -1;
	size_t length=strlen(text);
	char*line=malloc(length+2);
	if(!line){free(text);return -1;}
	memcpy(line,text,length);line[length++]='\n';
	int result=security_write(d,line,length);
	free(line);
	free(text);
	return result;
}

int logd_security_sync(logd *d)
{
	if (!d->security_dirty)
		return 0;
	if (d->security_file < 0 || fsync(d->security_file) < 0) {
		if (d->security_file >= 0)
			close(d->security_file);
		d->security_file = -1;
		d->security_dirty = false;
		return -1;
	}
	d->security_dirty = false;
	return 0;
}

void logd_security_close(logd*d)
{
	(void)logd_security_sync(d);
	if(d->security_file>=0){close(d->security_file);d->security_file=-1;}
}

void logd_clear(logd*d){
	memset(d->ring,0,sizeof(d->ring));
	for(unsigned i=0;i<LOGD_BUCKETS;i++)for(logd_source*s=d->sources[i];s;s=s->next)s->records=0;
	d->dirty=true;
}

void logd_free(logd*d){
	for(unsigned i=0;i<LOGD_BUCKETS;i++){
		logd_source*s=d->sources[i],*next;
		while(s){next=s->next;free(s);s=next;}
		d->sources[i]=NULL;
	}
}

int logd_boot(logd*d){
	const char*path="/run/logd-boot-id";
	unsigned char bytes[16];
	struct stat st;
	int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
	if(fd>=0){
		bool valid=fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&!st.st_uid&&!(st.st_mode&0022)&&
			read(fd,d->boot,32)==32;
		close(fd);
		d->boot[32]=0;
		if(valid&&strspn(d->boot,"0123456789abcdef")==32)return 0;
		return -1;
	}
	if(errno!=ENOENT)return -1;
	if(getrandom(bytes,sizeof(bytes),GRND_NONBLOCK)==(ssize_t)sizeof(bytes)){
		for(unsigned i=0;i<sizeof(bytes);i++)snprintf(d->boot+i*2,3,"%02x",bytes[i]);
	}else{
		struct timespec wall,mono;
		clock_gettime(CLOCK_REALTIME,&wall),clock_gettime(CLOCK_MONOTONIC,&mono);
		snprintf(d->boot,sizeof(d->boot),"%016llx%016llx",
			(unsigned long long)wall.tv_sec*1000000000+wall.tv_nsec,
			(unsigned long long)mono.tv_sec*1000000000+mono.tv_nsec);
	}
	fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
	if(fd<0)return -1;
	ssize_t n=write(fd,d->boot,32);
	close(fd);
	return n==32?0:-1;
}

static ssize_t proc_read(pid_t pid,const char*name,char*text,size_t size){
	char path[64];
	snprintf(path,sizeof(path),"/proc/%d/%s",pid,name);
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	ssize_t n=read(fd,text,size-1);
	int saved=errno;
	close(fd);
	if(n>=0)text[n]=0;
	errno=saved;
	return n;
}

bool logd_exited(pid_t pid){
	char text[512];
	if(proc_read(pid,"stat",text,sizeof(text))<0)return errno==ENOENT||errno==ESRCH;
	char*end=strrchr(text,')');
	return end&&end[1]==' '&&(end[2]=='Z'||end[2]=='X');
}

void logd_identity(aux_log_record*r,pid_t pid,pid_t tid,uid_t uid,gid_t gid){
	char text[512];
	r->pid=pid,r->tid=tid,r->uid=uid,r->gid=gid;
	if(proc_read(pid,"comm",r->comm,sizeof(r->comm))>0){
		size_t len=strlen(r->comm);
		if(len&&r->comm[len-1]=='\n')r->comm[len-1]=0;
	}
	if(proc_read(pid,"cgroup",text,sizeof(text))>0&&!strncmp(text,"0::/system/",11)){
		size_t len=strcspn(text+11,"/\n");
		if(len>=sizeof(r->unit))len=sizeof(r->unit)-1;
		memcpy(r->unit,text+11,len);
		r->unit[len]=0;
	}
}

static logd_source*source_find(logd*d,const aux_log_record*r,pid_t pid,uid_t uid,unsigned*bucket){
	unsigned hash=(unsigned)pid*31+uid;
	for(const char*p=r->unit;*p;p++)hash=hash*33+(unsigned char)*p;
	*bucket=hash%=LOGD_BUCKETS;
	logd_source*s;
	for(s=d->sources[hash];s;s=s->next)if(s->pid==pid&&s->uid==uid&&!strcmp(s->unit,r->unit)&&
		(r->unit[0]||!strcmp(s->kind,r->source)))break;
	return s;
}

logd_source*logd_source_get(logd*d,const aux_log_record*r){
	uint64_t now=logd_now();
	pid_t pid=r->unit[0]?0:r->pid;
	uid_t uid=r->unit[0]?0:r->uid;
	unsigned hash;
	logd_source*s=source_find(d,r,pid,uid,&hash);
	if(s)return s;
	/*
	 * Processes are made at will, so past a limit they share one source and
	 * its budget. Nothing is evicted: that would hand out a new budget.
	 */
	if(!r->unit[0]&&strcmp(r->source,"kernel")){
		unsigned own=0,all=0;
		for(unsigned i=0;i<LOGD_BUCKETS;i++)for(s=d->sources[i];s;s=s->next){
			if(s->unit[0]||s->pid<0||!strcmp(s->kind,"kernel"))continue;
			all++,own+=s->uid==uid;
		}
		if((uid&&own>=LOGD_UID_SOURCES)||all>=LOGD_SOURCES){
			pid=-1;
			if(all>=LOGD_SOURCES&&!own)uid=(uid_t)-1;
			if((s=source_find(d,r,pid,uid,&hash)))return s;
		}
	}
	if(!(s=calloc(1,sizeof(*s))))return NULL;
	s->pid=pid,s->uid=uid,s->tokens=LOGD_BURST,s->refill=now,s->seen=now,s->summary=now;
	snprintf(s->kind,sizeof(s->kind),"%s",r->source);
	snprintf(s->unit,sizeof(s->unit),"%s",r->unit);
	s->next=d->sources[hash],d->sources[hash]=s;
	return s;
}

/* Escape controls and broken UTF-8 before a log reaches a terminal or the bus. */
static void clean(char*out,size_t size,const char*in){
	size_t used=0;
	while(*in&&used+1<size){
		unsigned char c=(unsigned char)*in;
		unsigned n=c<0x80?1:c>=0xc2&&c<=0xdf?2:c>=0xe0&&c<=0xef?3:c>=0xf0&&c<=0xf4?4:0;
		bool valid=n!=0;
		for(unsigned j=1;valid&&j<n;j++)if((in[j]&0xc0)!=0x80)valid=false;
		if(valid&&n>=3&&((c==0xe0&&(unsigned char)in[1]<0xa0)||(c==0xed&&(unsigned char)in[1]>=0xa0)||
			(c==0xf0&&(unsigned char)in[1]<0x90)||(c==0xf4&&(unsigned char)in[1]>=0x90)))valid=false;
		if(!valid||c<32||c==127){
			if(used+4>=size)break;
			snprintf(out+used,size-used,"\\x%02x",c);
			used+=4,in++;
		}else{
			if(used+n>=size)break;
			memcpy(out+used,in,n);
			used+=n,in+=n;
		}
	}
	out[used]=0;
}

static uint64_t file_start(int fd,const struct stat*st){
	char first[256];
	ssize_t n=read(fd,first,sizeof(first)-1);
	if(n>0){
		first[n]=0;
		const char*p=strstr(first,"\"received\":");
		if(p){
			char*end;
			uint64_t time=strtoull(p+11,&end,10);
			if(time&&*end==',')return time;
		}
	}
	return (uint64_t)st->st_mtime*1000000;
}

static void file_write(logd*d,const char*text,size_t len){
	char rotated[1024];
	struct stat st;
	if(!d->file_path)return;
	if(d->file<0){
		uint64_t now=logd_now();
		if(now<d->file_retry)return;
		d->file_retry=now+1000000;
		d->file=open(d->file_path,O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
		if(d->file<0)return;
		if(fstat(d->file,&st)<0||!S_ISREG(st.st_mode)){close(d->file);d->file=-1;d->file_path=NULL;return;}
		d->file_size=st.st_size;
	}
	if(d->file_size+len>d->max_size){
		close(d->file),d->file=-1;
		if(snprintf(rotated,sizeof(rotated),"%s.1",d->file_path)>=(int)sizeof(rotated)||
			rename(d->file_path,rotated)<0){d->file_path=NULL;return;}
		if(d->file_size>d->max_size)(void)unlink(rotated);
		d->file=open(d->file_path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
		if(d->file<0){d->file_path=NULL;return;}
		d->file_size=0;
	}
	ssize_t n=write(d->file,text,len);
	if(n>0)d->file_size+=(size_t)n;
	if(n!=(ssize_t)len){close(d->file);d->file=-1;d->file_path=NULL;}
}

static void store(logd*d,logd_source*s,const aux_log_record*r){
	logd_slot*slot=NULL;
	char*line;
	int n;
	for(unsigned i=0;i<LOGD_RECORDS;i++){
		logd_slot*c=&d->ring[i];
		if(s->records>=LOGD_SOURCE_RECORDS&&(!c->record.seq||c->source!=s))continue;
		if(!slot||c->record.seq<slot->record.seq)slot=c;
	}
	if(!slot)return;
	if(slot->record.seq)slot->source->records--;
	slot->source=s,slot->stored=logd_now(),slot->record=*r;
	slot->record.seq=d->next++;
	clean(slot->record.tag,sizeof(slot->record.tag),r->tag);
	clean(slot->record.message,sizeof(slot->record.message),r->message);
	clean(slot->record.comm,sizeof(slot->record.comm),r->comm);
	clean(slot->record.unit,sizeof(slot->record.unit),r->unit);
	snprintf(slot->record.boot,sizeof(slot->record.boot),"%s",d->boot);
	s->records++;
	d->dirty=true;
	/* Two extra bytes let the console copy end in CRLF in one write. */
	if(!(line=malloc(8194)))return;
	n=aux_log_json(&slot->record,line,8192);
	if(n>0&&n<8192)file_write(d,line,(size_t)n);
	/* Kernel records already have a console backend. Never echo them. */
	if(strcmp(r->source,"kernel")&&r->level<=d->console_level&&d->console>=0){
		n=aux_log_format(&slot->record,line,8192);
		if(n>0&&n<8192){
			if(line[n-1]=='\n')n--;
			if(n&&line[n-1]=='\r')n--;
			line[n++]='\r',line[n++]='\n',line[n]=0;
			(void)write(d->console,line,(size_t)n);
		}
	}
	free(line);
}

int logd_push(logd*d,aux_log_record*r){
	logd_source*s=logd_source_get(d,r);
	if(!s)return -ENOMEM;
	uint64_t now=logd_now(),tokens=(now-s->refill)/(1000000/LOGD_RATE);
	struct timespec ts;
	s->seen=now;
	if(r->level>d->level)return 0;
	if(!r->time)r->time=now;
	clock_gettime(CLOCK_REALTIME,&ts);
	r->received=(uint64_t)ts.tv_sec*1000000+(uint64_t)ts.tv_nsec/1000;
	if(!r->realtime)r->realtime=r->time<=now&&r->received>=now-r->time?r->received-(now-r->time):r->received;
	if(!r->buffer[0])snprintf(r->buffer,sizeof(r->buffer),"%s",!strcmp(r->source,"kernel")?"kernel":r->unit[0]?"system":"main");
	s->last=*r;
	if(tokens){
		s->tokens=tokens>=LOGD_BURST-s->tokens?LOGD_BURST:s->tokens+(unsigned)tokens;
		s->refill+=tokens*(1000000/LOGD_RATE);
	}
	if(!s->tokens){
		if(!s->suppressed||r->level<s->suppressed_level)s->suppressed_level=r->level;
		s->suppressed++;
		d->suppressed++;
		return -EAGAIN;
	}
	s->tokens--;
	store(d,s,r);
	return 0;
}

void logd_summaries(logd*d){
	uint64_t now=logd_now();
	if(now-d->maintenance<1000000)return;
	d->maintenance=now;
	for(unsigned i=0;i<LOGD_RECORDS;i++){
		logd_slot*slot=&d->ring[i];
		if(slot->record.seq&&d->max_age&&now-slot->stored>=d->max_age){
			slot->source->records--,slot->record.seq=0,d->dirty=true;
		}
	}
	for(unsigned i=0;i<LOGD_BUCKETS;i++){
		logd_source**at=&d->sources[i],*s;
		while((s=*at)){
			if(s->suppressed&&now-s->summary>=1000000){
				snprintf(s->last.message,sizeof(s->last.message),"%llu messages suppressed",(unsigned long long)s->suppressed);
				/* A run of informational records is not a warning. */
				s->last.level=s->suppressed_level;
				s->last.time=now;
				struct timespec wall;
				clock_gettime(CLOCK_REALTIME,&wall);
				s->last.realtime=s->last.received=(uint64_t)wall.tv_sec*1000000+wall.tv_nsec/1000;
				store(d,s,&s->last);
				s->suppressed=0,s->suppressed_level=0,s->summary=now;
			}
			if(!s->records&&now-s->seen>60000000){*at=s->next;free(s);}
			else at=&s->next;
		}
	}
	if(d->file_path){
		char path[1024];
		struct stat st;
		uint64_t wall=(uint64_t)time(NULL)*1000000;
		for(unsigned i=0;i<2;i++){
			snprintf(path,sizeof(path),"%s%s",d->file_path,i?".1":"");
			int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
			if(fd<0)continue;
			bool valid=fstat(fd,&st)==0&&S_ISREG(st.st_mode);
			uint64_t start=valid&&d->max_age?file_start(fd,&st):0;
			close(fd);
			if(!valid||((uint64_t)st.st_size<=d->max_size&&(!start||wall<start||wall-start<d->max_age)))continue;
			if(!i&&d->file>=0){close(d->file);d->file=-1;}
			(void)unlink(path);
		}
	}
}

void logd_kernel(logd*d,const char*line){
	const char*text=line;
	uint64_t time=logd_now();
	int level=AUX_LOG_INFO;
	char*end;
	if(line[0]=='['){
		uint64_t seconds=strtoull(line+1,&end,10);
		if(*end=='.'){
			uint64_t micros=strtoull(end+1,&end,10);
			if(*end==']'){
				time=seconds*1000000+micros;
				text=end+1;
				while(*text==' ')text++;
				for(int i=0;i<=AUX_LOG_VERBOSE;i++){
					const char*name=aux_log_level_name(i);
					size_t n=strlen(name);
					if(!strncmp(text,name,n)&&text[n]==':'){
						level=i,text+=n+1;
						while(*text==' ')text++;
						break;
					}
				}
			}
		}
	}else{
		unsigned long priority=strtoul(line,&end,10);
		const char*stamp=*end==','?strchr(end+1,','):NULL;
		if(stamp){
			uint64_t micros=strtoull(stamp+1,&end,10);
			const char*body=*end==','?strchr(end+1,';'):NULL;
			if(body)level=priority&7,time=micros,text=body+1;
		}
	}
	char message[AUX_LOG_TEXT_MAX];
	snprintf(message,sizeof(message),"%s",text);
	size_t len=strlen(message);
	while(len&&(message[len-1]=='\n'||message[len-1]=='\r'))message[--len]=0;
	aux_log_record r={.level=level,.time=time};
	strcpy(r.source,"kernel"),strcpy(r.tag,"kernel"),strcpy(r.comm,"kernel");
	snprintf(r.message,sizeof(r.message),"%s",message);
	logd_push(d,&r);
}
