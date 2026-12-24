/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<aux-log.h>
#include<errno.h>
#include<pthread.h>
#include<stdio.h>
#include<string.h>
#include<stdlib.h>
#include<unistd.h>

static int log_bus=-1;
static pthread_mutex_t log_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t log_once=PTHREAD_ONCE_INIT;

static void log_prepare(void){pthread_mutex_lock(&log_lock);}
static void log_parent(void){pthread_mutex_unlock(&log_lock);}
static void log_child(void){
	if(log_bus>=0)close(log_bus);
	log_bus=-1;
	log_lock=(pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
}
static void log_init(void){(void)pthread_atfork(log_prepare,log_parent,log_child);}

static void put_int(ipcbus_writer*w,const char*key,int64_t value){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,value);
}

static void put_string(ipcbus_writer*w,const char*key,const char*value){
	if(!value)return;
	ipcbus_write_key(w,key);
	ipcbus_write_string(w,value);
}

const char*aux_log_level_name(int level){
	static const char*const names[]={"EMERG","ALERT","CRIT","ERROR","WARN","NOTICE","INFO","DEBUG","VERB"};
	return level>=0&&level<=AUX_LOG_VERBOSE?names[level]:"UNKNOWN";
}

int aux_vlog(int level,const char*tag,const char*fmt,va_list ap){
	char message[AUX_LOG_TEXT_MAX];
	uint64_t buffer[128];
	ipcbus_writer w;
	int saved=errno,r;
	if(level<0||level>AUX_LOG_VERBOSE||!tag||!tag[0]||strlen(tag)>=AUX_LOG_TAG_MAX||!fmt){errno=EINVAL;return -1;}
	if(vsnprintf(message,sizeof(message),fmt,ap)<0)return -1;
	pthread_once(&log_once,log_init);
	if(pthread_mutex_trylock(&log_lock)){errno=EAGAIN;return -1;}
	if(log_bus<0&&(log_bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MIN))<0){pthread_mutex_unlock(&log_lock);return -1;}
	ipcbus_writer_init(&w,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&w);
	put_int(&w,"level",level);
	put_string(&w,"tag",tag);
	put_string(&w,"message",message);
	ipcbus_write_map_end(&w);
	r=ipcbus_call_method_oneway_writer(log_bus,AUX_LOG_PATH,"Write",&w);
	ipcbus_writer_fini(&w);
	pthread_mutex_unlock(&log_lock);
	if(r==0)errno=saved;
	return r;
}

int aux_log(int level,const char*tag,const char*fmt,...){
	va_list ap;
	int r;
	va_start(ap,fmt);
	r=aux_vlog(level,tag,fmt,ap);
	va_end(ap);
	return r;
}

static int64_t get_int(ipcbus_view value,const char*key){
	int64_t n=0;
	(void)ipcbus_view_int(ipcbus_view_get(value,key),&n);
	return n;
}

static void get_string(ipcbus_view value,const char*key,char*text,size_t size){
	const char*s=ipcbus_view_string(ipcbus_view_get(value,key),NULL);
	snprintf(text,size,"%s",s?:"");
}

int aux_log_read(int bus,aux_log_query*q,aux_log_read_fn fn,void*opaque,uint64_t*lost){
	ipcbus_writer w;
	ipcbus_result result={.timeout_ms=1000};
	ipcbus_view records;
	int r;
	if(!q){errno=EINVAL;return -1;}
	if(q->timeout_ms>0)result.timeout_ms=q->timeout_ms;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	put_int(&w,"cursor",q->cursor);
	put_int(&w,"epoch",q->epoch);
	put_int(&w,"level",q->level);
	put_int(&w,"pid",q->pid);
	put_int(&w,"since",q->since);
	put_int(&w,"until",q->until);
	put_string(&w,"tag",q->tag);
	put_string(&w,"source",q->source);
	put_string(&w,"unit",q->unit);
	put_string(&w,"boot",q->boot);
	put_string(&w,"buffer",q->buffer);
	ipcbus_write_map_end(&w);
	r=ipcbus_call_method_writer(bus,AUX_LOG_PATH,"Read",&w,&result);
	ipcbus_writer_fini(&w);
	if(r<0)return -1;
	if(result.status<0){errno=-result.status;r=-1;goto out;}
	records=ipcbus_view_get(result.value,"records");
	r=(int)ipcbus_view_count(records);
	q->cursor=get_int(result.value,"cursor");
	q->epoch=get_int(result.value,"epoch");
	q->cleared=get_int(result.value,"cleared");
	q->oldest=get_int(result.value,"oldest");
	if(lost)*lost=get_int(result.value,"lost");
	for(int i=0;fn&&i<r;i++){
		ipcbus_view v=ipcbus_view_at(records,i);
		aux_log_record record={
			.seq=get_int(v,"seq"),.time=get_int(v,"time"),.level=get_int(v,"level"),
			.pid=get_int(v,"pid"),.uid=get_int(v,"uid"),.tid=get_int(v,"tid"),.gid=get_int(v,"gid"),
			.realtime=get_int(v,"realtime"),.facility=get_int(v,"facility"),
			.received=get_int(v,"received"),
		};
		get_string(v,"tag",record.tag,sizeof(record.tag));
		get_string(v,"source",record.source,sizeof(record.source));
		get_string(v,"message",record.message,sizeof(record.message));
		get_string(v,"unit",record.unit,sizeof(record.unit));
		get_string(v,"boot",record.boot,sizeof(record.boot));
		get_string(v,"comm",record.comm,sizeof(record.comm));
		get_string(v,"buffer",record.buffer,sizeof(record.buffer));
		get_string(v,"stream",record.stream,sizeof(record.stream));
		get_string(v,"fields",record.fields,sizeof(record.fields));
		fn(&record,opaque);
	}
out:
	ipcbus_result_release(bus,&result);
	return r;
}

int aux_log_format(const aux_log_record*r,char*text,size_t size){
	return snprintf(text,size,"[%5llu.%06llu] %s: %s[%d]: %s\n",
		(unsigned long long)(r->time/1000000),(unsigned long long)(r->time%1000000),
		aux_log_level_name(r->level),r->tag,(int)r->pid,r->message);
}

static size_t json_string(char*out,size_t size,const char*s){
	size_t n=0;
	if(size)out[n++]='"';
	for(;*s;s++){
		unsigned char c=(unsigned char)*s;
		if(n+7>=size)return size;
		if(c=='"'||c=='\\')out[n++]='\\',out[n++]=c;
		else if(c<32){snprintf(out+n,size-n,"\\u%04x",c);n+=6;}
		else out[n++]=c;
	}
	if(n+2>=size)return size;
	out[n++]='"',out[n]=0;
	return n;
}

int aux_log_json(const aux_log_record*r,char*text,size_t size){
	int n=snprintf(text,size,"{\"seq\":%llu,\"time\":%llu,\"realtime\":%llu,\"received\":%llu,\"pid\":%d,\"tid\":%d,"
		"\"uid\":%u,\"gid\":%u,\"level\":%d,\"facility\":%d",
		(unsigned long long)r->seq,(unsigned long long)r->time,(unsigned long long)r->realtime,(unsigned long long)r->received,
		r->pid,r->tid,r->uid,r->gid,r->level,r->facility);
	if(n<0||(size_t)n>=size)return -1;
	const char*keys[]={"boot","unit","comm","tag","source","stream","buffer","message","fields"};
	const char*values[]={r->boot,r->unit,r->comm,r->tag,r->source,r->stream,r->buffer,r->message,r->fields};
	size_t used=n;
	for(unsigned i=0;i<sizeof(keys)/sizeof(keys[0]);i++){
		n=snprintf(text+used,size-used,",\"%s\":",keys[i]);
		if(n<0||(size_t)n>=size-used)return -1;
		used+=n;
		if(!strcmp(keys[i],"fields")){
			const char*fields=r->fields[0]?r->fields:"{}";
			size_t len=strlen(fields);
			if(len>=size-used)return -1;
			memcpy(text+used,fields,len+1),used+=len;
			continue;
		}
		size_t len=json_string(text+used,size-used,values[i]);
		if(len>=size-used)return -1;
		used+=len;
	}
	if(used+3>=size)return -1;
	memcpy(text+used,"}\n",3);
	return used+2;
}
