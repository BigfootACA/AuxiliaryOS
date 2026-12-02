/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * busctl: what is on IPCBUS, and talking to it
 *
 *   busctl list [PREFIX]              every name: kind, owner, ids, mode, description
 *   busctl tree [PREFIX]              the same, by path
 *   busctl introspect PATH            what is at PATH, properties with their values
 *   busctl call PATH NAME [VALUE]     call a method and print its answer
 *   busctl call-oneway PATH NAME [VALUE]
 *   busctl get PATH NAME              a property's value
 *   busctl props PATH                 every property at PATH, at one moment
 *   busctl set PATH NAME VALUE        write a property
 *   busctl watch PATH NAME            a channel's events, a property's changes,
 *                                     or a method coming and going
 *   busctl watch PREFIX               every event and change under PREFIX
 *   busctl names [PREFIX]             the names there are, then as they come and go
 *   busctl monitor [PREFIX]           calls, answers, events and changes as they go by
 *   busctl wait PATH NAME             until the name is there
 *   busctl stats                      what the kernel holds
 *   busctl ping [-c COUNT]            how long the kernel takes to answer
 *   busctl policy [list]              who may make names where
 *   busctl policy set PREFIX UID [GID]
 *   busctl policy rm PREFIX
 *   busctl emit PATH NAME [VALUE]     send one event on a channel made for it
 *   busctl serve PATH NAME [VALUE]    answer calls with VALUE, or what they sent
 *
 * Options, anywhere: --json, everything printed as JSON, one record a line
 * for what goes on; --timeout MS, how long a call or a wait may take.
 *
 * A value is JSON, or taken as a string when it is not, see value.c. Exits
 * 0 when all went well, 1 when it did not, 2 for a command it cannot run.
 */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include"busctl.h"

#define BUS_PATH "/bus"
#define KERNEL_PATH "/kernel/ipcbus"

static bool json;
static int timeout_ms;
static int bus=-1;
static char listing_where[2*IPCBUS_PATH_MAX+IPCBUS_NAME_MAX+96];

static void usage(FILE*f){
	fputs("usage: busctl [--json] [--timeout MS] [--shm-out FILE] COMMAND [ARGS]\n"
		"  --timeout -1 waits without a call deadline\n"
		"  --shm-out FILE writes the bytes of the reply's one SHM value to FILE\n"
		"\n"
		"  list [PREFIX]                 every name: kind, owner, ids, mode, description\n"
		"  tree [PREFIX]                 the same, by path\n"
		"  introspect PATH               what is at PATH, properties with their values\n"
		"  call PATH NAME [VALUE]        call a method and print its answer\n"
		"  call-oneway PATH NAME [VALUE] call one, and wait for no answer\n"
		"  get PATH NAME                 a property's value\n"
		"  props PATH                    every property at PATH, at one moment\n"
		"  set PATH NAME VALUE           write a property\n"
		"  watch PATH NAME               a channel's events, a property's changes, a method's comings and goings\n"
		"  watch PREFIX                  every event and change under PREFIX\n"
		"  names [PREFIX]                the names there are, then as they come and go\n"
		"  monitor [PREFIX]              calls, answers, events and changes as they go by\n"
		"  wait PATH NAME                until the name is there\n"
		"  stats                         what the kernel holds\n"
		"  ping [-c COUNT]               how long the kernel takes to answer\n"
		"  policy [list]                 who may make names where\n"
		"  policy set PREFIX UID [GID]   only UID, and GID's members, may make names under PREFIX\n"
		"  policy rm PREFIX              anyone may again\n"
		"  emit PATH NAME [VALUE]        send one event on a channel made for it\n"
		"  serve PATH NAME [VALUE]       answer calls with VALUE, or with what they sent\n"
		"\n"
		"A VALUE is JSON, or a string when it is not; {\"$blob\": base64} is bytes,\n"
		"{\"$fd\": path} a descriptor of the file, {\"$int\": \"text\"} a large integer.\n",f);
}

// why a call or a request failed, as people read it
static const char*explain(int e){
	switch(e){
		case EACCES:
		case EPERM:return "permission denied";
		case ENOENT:return "nothing by that name";
		case ETIMEDOUT:return "no answer in time";
		case EDEADLK:return "it is this bus's own";
		default:return strerror(e);
	}
}

static int failed(const char*what,int e){
	fprintf(stderr,"busctl: %s: %s\n",what,explain(e));
	return 1;
}

// VALUE as a value written to w, which is then the caller's to finish
static int argument(ipcbus_writer*w,const char*text){
	char error[160];
	ipcbus_writer_init(w,NULL,0);
	if(value_parse(w,text,false,error,sizeof(error))){
		fprintf(stderr,"busctl: %s: %s\n",text,error);
		ipcbus_writer_fini(w);
		return 2;
	}
	return 0;
}

static const char*kind_name(int64_t kind){
	switch(kind){
		case IPCBUS_OBJ_CHANNEL:return "channel";
		case IPCBUS_OBJ_METHOD:return "method";
		case IPCBUS_OBJ_PROPERTY:return "property";
		default:return "?";
	}
}

static const char*type_name(uint32_t type){
	static const char*const names[]={
		[IPCBUS_MSG_EVENT]="event",[IPCBUS_MSG_CALL]="call",[IPCBUS_MSG_REPLY]="reply",
		[IPCBUS_MSG_LOST]="lost",[IPCBUS_MSG_HANGUP]="down",[IPCBUS_MSG_UP]="up",
		[IPCBUS_MSG_CHANGED]="changed",[IPCBUS_MSG_SET]="set",[IPCBUS_MSG_NAME_ACQUIRED]="acquired",
		[IPCBUS_MSG_NAME_LOST]="name-lost",[IPCBUS_MSG_ACTIVATE]="activate",
	};
	return type<sizeof(names)/sizeof(*names)&&names[type]?names[type]:"?";
}

static const char*string_of(ipcbus_view map,const char*key){
	const char*s=ipcbus_view_string(ipcbus_view_get(map,key),NULL);
	return s?s:"";
}

static int64_t int_of(ipcbus_view map,const char*key){
	int64_t v=0;
	(void)ipcbus_view_int(ipcbus_view_get(map,key),&v);
	return v;
}

static int print_answer(ipcbus_view v){
	char*text;
	if(ipcbus_view_type(v)==IPCBUS_TYPE_INVALID)return 0;
	text=value_string(v,json?-1:2);
	if(!text){
		fprintf(stderr,"busctl: formatting value: %s\n",strerror(errno));
		return 1;
	}
	printf("%s\n",text);
	free(text);
	return 0;
}

static unsigned record_writes;

static int write_record(const void*data,size_t size){
	const unsigned char*at=data;
	while(size){
		ssize_t sent=write(STDOUT_FILENO,at,size);
		record_writes++;
		if(sent>0){at+=(size_t)sent,size-=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		return -1;
	}
	return 0;
}


static int print_json_answer(const char*prefix,ipcbus_view value,const char*suffix){
	char*text=NULL,*record=NULL;
	size_t prefix_len=strlen(prefix),suffix_len=strlen(suffix),value_len;
	int r=1;
	if(ipcbus_view_type(value)==IPCBUS_TYPE_INVALID){
		text=malloc(5);
		if(text){
			value_len=4;
			memcpy(text,"null",5);
		}
	}else{
		text=value_string(value,-1);
		value_len=text?strlen(text):0;
	}
	if(!text)goto done;
	if(prefix_len>SIZE_MAX-suffix_len-value_len-2){errno=ENOMEM;goto done;}
	if(!(record=malloc(prefix_len+value_len+suffix_len+2)))goto done;
	memcpy(record,prefix,prefix_len);
	memcpy(record+prefix_len,text,value_len);
	memcpy(record+prefix_len+value_len,suffix,suffix_len);
	record[prefix_len+value_len+suffix_len]='\n';
	if(write_record(record,prefix_len+value_len+suffix_len+1))
		goto done;
	r=0;
done:
	free(record);
	free(text);
	return r;
}

void busctl_test_record_writes_reset(void){record_writes=0;}
unsigned busctl_test_record_writes(void){return record_writes;}
int busctl_test_json_answer(void){
	ipcbus_writer writer;
	const void*data=NULL;
	size_t length=0;
	ipcbus_view view;
	char error[64]={0};
	int r=-1;
	ipcbus_writer_init(&writer,NULL,0);
	if(value_parse(&writer,"{\"record\":\"kept beside logs\"}",true,error,sizeof(error)))goto out;
	if(ipcbus_writer_finish(&writer,&data,&length))goto out;
	view=ipcbus_view_root(data,length,NULL);
	r=print_json_answer("{\"value\":",view,"}");
out:
	ipcbus_writer_fini(&writer);
	return r;
}

/* ------------------------------------------------------------- listings */

// A page's entries, sorted by path/name/kind.
typedef struct entry{
	const char*path;
	const char*name;
	ipcbus_view v;
}entry;

// One ordered page; its views stay in res until released.
static entry*listing(const char*prefix,ipcbus_list_cursor*cursor,ipcbus_result*res,size_t*count){
	entry*e;
	size_t n;
	if(!prefix)prefix="/";
	snprintf(listing_where,sizeof(listing_where),"%s.ListPage prefix=%s after=%s/%s kind=%u",
		BUS_PATH,prefix,cursor->path[0]?cursor->path:"<start>",cursor->name,cursor->kind);
	*res=(ipcbus_result){.timeout_ms=timeout_ms};
	ipcbus_view unavailable={0};
	if(ipcbus_list_page_ex(bus,prefix,cursor,res,&unavailable)<0)return NULL;
	if(res->status<0||(res->flags&IPCBUS_MSGF_ERROR)){
		int r=res->status<0?-res->status:EIO;
		ipcbus_result_release(bus,res);
		errno=r;
		return NULL;
	}
	for(size_t i=0;i<ipcbus_view_count(unavailable);i++){
		ipcbus_view issue=ipcbus_view_at(unavailable,i);
		fprintf(stderr,"busctl: %s: unavailable service=%s path=%s name=%s stage=%s: %s\n",
			listing_where,string_of(issue,"service"),string_of(issue,"path"),
			string_of(issue,"name"),string_of(issue,"stage"),explain((int)int_of(issue,"error")));
	}
	n=ipcbus_view_count(res->value);
	if(!(e=calloc(n?n:1,sizeof(*e)))){
		ipcbus_result_release(bus,res);
		errno=ENOMEM;
		return NULL;
	}
	for(size_t i=0;i<n;i++){
		e[i].v=ipcbus_view_at(res->value,i);
		e[i].path=string_of(e[i].v,"path");
		e[i].name=string_of(e[i].v,"name");
		int error=(int)int_of(e[i].v,"error");
		if(error)fprintf(stderr,"busctl: %s: unavailable path=%s name=%s service=%s bus=%lld pid=%lld stage=%s: %s\n",
			listing_where,e[i].path,e[i].name,int_of(e[i].v,"pid")?"userspace":"kernel",
			(long long)int_of(e[i].v,"bus"),(long long)int_of(e[i].v,"pid"),
			string_of(e[i].v,"stage"),explain(error));
	}
	*count=n;
	return e;
}

static void print_owner(ipcbus_view v){
	int64_t pid=int_of(v,"pid");
	if(pid)printf("pid %-6lld",(long long)pid);
	else printf("%-10s","kernel");
	printf(" uid %-5lld gid %-5lld %04llo",(long long)int_of(v,"uid"),(long long)int_of(v,"gid"),(long long)int_of(v,"mode"));
}

static void print_description(ipcbus_view v){
	ipcbus_view d=ipcbus_view_get(v,"description");
	if(ipcbus_view_type(d)==IPCBUS_TYPE_INVALID||ipcbus_view_is_null(d))return;
	fputs("  ",stdout);
	value_print(stdout,d,-1);
}

static int do_list(const char*prefix,bool tree){
	ipcbus_result res;
	ipcbus_list_cursor cursor={0};
	char last[IPCBUS_PATH_MAX]={0};
	bool first=true;
	size_t n;
	entry*e=listing(prefix?prefix:"/",&cursor,&res,&n);
	if(!e)return failed(listing_where,errno);
	if(json)putchar('[');
	for(;;){
		for(size_t i=0;i<n;i++){
			if(json){
				if(!first)putchar(',');
				first=false;
				value_print(stdout,e[i].v,-1);
				continue;
			}
			if(tree){
				if(strcmp(last,e[i].path))printf("%s\n",e[i].path);
				strlcpy(last,e[i].path,sizeof(last));
				printf("  %-9s %-28s ",kind_name(int_of(e[i].v,"kind")),e[i].name);
			}else printf("%-9s %s%s%s  ",kind_name(int_of(e[i].v,"kind")),e[i].path,strcmp(e[i].path,"/")?"/":"",e[i].name);
			print_owner(e[i].v);
			print_description(e[i].v);
			if(int_of(e[i].v,"error"))printf("  [unavailable: %s]",explain((int)int_of(e[i].v,"error")));
			putchar('\n');
		}
		fflush(stdout);
		free(e);
		ipcbus_result_release(bus,&res);
		if(cursor.done)break;
		if(!(e=listing(prefix?prefix:"/",&cursor,&res,&n)))return failed(listing_where,errno);
	}
	if(json)puts("]");
	return 0;
}

static int do_introspect(const char*path){
	ipcbus_result res,props={.timeout_ms=timeout_ms};
	ipcbus_list_cursor cursor={0};
	bool have_props;
	size_t n,shown=0;
	entry*e=listing(path,&cursor,&res,&n);
	if(!e)return failed(listing_where,errno);
	have_props=ipcbus_read_properties(bus,path,&props)>=0&&props.status>=0;
	for(;;){
		for(size_t i=0;i<n;i++){
			int64_t kind=int_of(e[i].v,"kind");
			if(strcmp(e[i].path,path))continue;
			shown++;
			printf("%-9s %-28s ",kind_name(kind),e[i].name);
			print_owner(e[i].v);
			print_description(e[i].v);
			putchar('\n');
			if(kind==IPCBUS_OBJ_PROPERTY&&have_props){
				ipcbus_view v=ipcbus_view_get(props.value,e[i].name);
				if(ipcbus_view_type(v)!=IPCBUS_TYPE_INVALID){
					fputs("          = ",stdout);
					value_print(stdout,v,-1);
					putchar('\n');
				}
			}
		}
		free(e);
		ipcbus_result_release(bus,&res);
		if(cursor.done)break;
		if(!(e=listing(path,&cursor,&res,&n))){
			int r=errno;
			ipcbus_result_release(bus,&props);
			return failed(listing_where,r);
		}
	}
	if(!shown)fprintf(stderr,"busctl: nothing at %s\n",path);
	ipcbus_result_release(bus,&props);
	return shown?0:1;
}

/* ---------------------------------------------------------------- calls */

// an answer that failed: its error name and message, or what the status says
static int bad_answer(const char*what,ipcbus_view value,uint32_t flags,int32_t status){
	const char*message=NULL,*name=ipcbus_error_name(value,flags,&message);
	// the name and message are whatever the method said: shown, never acted on by the terminal
	if(name){
		fprintf(stderr,"busctl: %s: ",what);
		text_print(stderr,name);
		if(message){
			fputs(": ",stderr);
			text_print(stderr,message);
		}
		fputs("\n",stderr);
	}else fprintf(stderr,"busctl: %s: status %d%s%s\n",what,(int)status,status<0?", ":"",status<0?strerror((int)-status):"");
	return 1;
}

static int do_call(const char*path,const char*name,const char*value,bool oneway){
	ipcbus_result res={.timeout_ms=timeout_ms};
	ipcbus_writer w;
	int r;
	if(value&&(r=argument(&w,value)))return r;
	if(!value)ipcbus_writer_init(&w,NULL,0);
	if(oneway)r=ipcbus_call_method_oneway_writer(bus,path,name,&w);
	else r=ipcbus_call_method_writer(bus,path,name,&w,&res);
	value_fds_close(&w);
	ipcbus_writer_fini(&w);
	if(r<0)return failed(name,errno);
	if(oneway)return 0;
	if(res.status<0||(res.flags&IPCBUS_MSGF_ERROR))r=bad_answer(name,res.value,res.flags,res.status);
	else{
		if(json){
			char prefix[96];
			snprintf(prefix,sizeof(prefix),"{\"status\":%d,\"value\":",(int)res.status);
			if(print_json_answer(prefix,res.value,"}"))r=failed(name,errno);
		}else r=print_answer(res.value);
	}
	ipcbus_result_release(bus,&res);
	return r;
}

static int do_get(const char*path,const char*name){
	ipcbus_result res={.timeout_ms=timeout_ms};
	int r=0;
	if(ipcbus_read_property(bus,path,name,&res)<0)return failed(name,errno);
	if(json){
		char prefix[96];
		snprintf(prefix,sizeof(prefix),"{\"version\":%llu,\"pid\":%d,\"value\":",
			(unsigned long long)res.version,(int)res.pid);
		if(print_json_answer(prefix,res.value,"}"))r=failed(name,errno);
	}else r=print_answer(res.value);
	ipcbus_result_release(bus,&res);
	return r;
}

static int do_props(const char*path){
	ipcbus_result res={.timeout_ms=timeout_ms};
	int r;
	if(ipcbus_read_properties(bus,path,&res)<0)return failed(path,errno);
	r=print_answer(res.value);
	ipcbus_result_release(bus,&res);
	return r;
}

static int do_set(const char*path,const char*name,const char*value){
	ipcbus_writer w;
	int r;
	if((r=argument(&w,value)))return r;
	r=ipcbus_write_property_writer(bus,path,name,&w);
	value_fds_close(&w);
	ipcbus_writer_fini(&w);
	return r<0?failed(name,errno):0;
}

/* -------------------------------------------------------- what goes on */

// a message a watch, names or a monitor gets, one line of it
static void print_message(const ipcbus_message*m,const char*path,const char*name){
	bool value=ipcbus_view_type(m->value)!=IPCBUS_TYPE_INVALID;
	path=m->path?m->path:path;
	name=m->name?m->name:name;
	if(json){
		printf("{\"type\":\"%s\"",type_name(m->type));
		if(path)printf(",\"path\":\"%s\",\"name\":\"%s\"",path,name?name:"");
		if(m->kind)printf(",\"kind\":\"%s\"",kind_name(m->kind));
		if(m->pid)printf(",\"pid\":%d,\"uid\":%u,\"bus\":%llu",(int)m->pid,(unsigned)m->uid,(unsigned long long)m->bus);
		if(m->type==IPCBUS_MSG_CALL||m->type==IPCBUS_MSG_REPLY)printf(",\"call\":%llu",(unsigned long long)m->call_id);
		if(m->type==IPCBUS_MSG_REPLY)printf(",\"status\":%d",(int)m->status);
		if(m->type==IPCBUS_MSG_LOST)printf(",\"lost\":%llu",(unsigned long long)m->lost);
		if(m->flags&IPCBUS_MSGF_NOREPLY)fputs(",\"oneway\":true",stdout);
		if(value){
			fputs(",\"value\":",stdout);
			value_print(stdout,m->value,-1);
		}
		puts("}");
		return;
	}
	printf("%-8s",type_name(m->type));
	if(path)printf(" %s%s%s",path,strcmp(path,"/")?"/":"",name?name:"");
	if(m->kind)printf(" (%s)",kind_name(m->kind));
	if(m->type==IPCBUS_MSG_CALL||m->type==IPCBUS_MSG_REPLY)printf(" #%llu",(unsigned long long)m->call_id);
	if(m->flags&IPCBUS_MSGF_NOREPLY)fputs(" one-way",stdout);
	if(m->pid)printf(" from pid %d uid %u",(int)m->pid,(unsigned)m->uid);
	else if(m->type!=IPCBUS_MSG_UP&&m->type!=IPCBUS_MSG_HANGUP&&m->type!=IPCBUS_MSG_LOST)fputs(" from the kernel",stdout);
	if(m->type==IPCBUS_MSG_REPLY)printf(" status %d",(int)m->status);
	if(m->type==IPCBUS_MSG_LOST)printf(" %llu lost",(unsigned long long)m->lost);
	if(value){
		putchar(' ');
		value_print(stdout,m->value,-1);
	}
	putchar('\n');
}

// what a watch of one name was made for, which its messages do not repeat
typedef struct named{
	const char*path;
	const char*name;
}named;

static void on_message(int b,int sub,const ipcbus_message*m,void*ud){
	const named*n=ud;
	(void)b;(void)sub;
	print_message(m,n?n->path:NULL,n?n->name:NULL);
	fflush(stdout);
}

// polling until killed, or until stop is set; false when polling failed
static bool run(volatile bool*stop,int ms){
	struct timespec ts;
	long long end=0;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	if(ms>0)end=(long long)ts.tv_sec*1000+ts.tv_nsec/1000000+ms;
	while(!stop||!*stop){
		long long now,left=-1;
		clock_gettime(CLOCK_MONOTONIC,&ts);
		now=(long long)ts.tv_sec*1000+ts.tv_nsec/1000000;
		if(ms>0){
			if(now>=end)return true;
			left=end-now;
		}
		if(ipcbus_poll(bus,(int)left)<0&&errno!=EINTR){
			failed("poll",errno);
			return false;
		}
	}
	return true;
}

static void watch_ready(void){
	if(json)puts("{\"type\":\"watch-ready\"}");
	else puts("watch ready");
	fflush(stdout);
}

// the kind of what is at path/name, 0 for nothing there now
static int64_t kind_at(const char*path,const char*name){
	ipcbus_result res;
	ipcbus_list_cursor cursor={0};
	int64_t kind=0;
	size_t n;
	bool past=false;
	do{
		entry*e=listing(path,&cursor,&res,&n);
		if(!e)return 0;
		for(size_t i=0;i<n;i++){
			if(strcmp(e[i].path,path)){past=true;break;}
			if(!strcmp(e[i].name,name))kind=int_of(e[i].v,"kind");
		}
		free(e);
		ipcbus_result_release(bus,&res);
	}while(!cursor.done&&!past);
	return kind;
}

static int do_watch(const char*path,const char*name){
	static named target;
	int r;
	if(!name){
		// every channel's events and property's changes under a prefix
		if(ipcbus_subscribe_prefix(bus,path,on_message,NULL)<0)return failed(path,errno);
		if(ipcbus_watch_properties(bus,path,on_message,NULL)<0)return failed(path,errno);
		watch_ready();
		return run(NULL,-1)?0:1;
	}
	target=(named){path,name};
	// what is there now decides; a channel may be subscribed to before it is made
	switch(kind_at(path,name)){
		case IPCBUS_OBJ_PROPERTY:r=ipcbus_watch_property(bus,path,name,on_message,&target);break;
		case IPCBUS_OBJ_METHOD:r=ipcbus_watch_method(bus,path,name,on_message,&target);break;
		default:r=ipcbus_subscribe(bus,path,name,on_message,&target);
	}
	if(r<0)return failed(name,errno);
	watch_ready();
	return run(NULL,-1)?0:1;
}

static int do_names(const char*prefix){
	ipcbus_result res;
	ipcbus_list_cursor cursor={0};
	size_t n;
	entry*e;
	// watched first, so nothing that comes meanwhile is missed
	if(ipcbus_watch_names(bus,prefix,on_message,NULL)<0)return failed(prefix,errno);
	do{
		if(!(e=listing(prefix,&cursor,&res,&n)))return failed(listing_where,errno);
		for(size_t i=0;i<n;i++){
			ipcbus_message m={.type=IPCBUS_MSG_UP,.path=e[i].path,.name=e[i].name,.kind=(uint16_t)int_of(e[i].v,"kind")};
			print_message(&m,NULL,NULL);
		}
		free(e);
		ipcbus_result_release(bus,&res);
	}while(!cursor.done);
	fflush(stdout);
	return run(NULL,-1)?0:1;
}

static int do_monitor(const char*prefix){
	if(ipcbus_monitor(bus,prefix,on_message,NULL)<0){
		if(errno==EACCES||errno==EPERM){
			fprintf(stderr,"busctl: monitoring %s is root's, or whoever its policy gives it to\n",prefix);
			return 1;
		}
		return failed(prefix,errno);
	}
	return run(NULL,-1)?0:1;
}

static volatile bool appeared;

static void on_appear(int b,int sub,const ipcbus_message*m,void*ud){
	const named*n=ud;
	(void)b;(void)sub;
	if(m->type==IPCBUS_MSG_UP&&m->path&&m->name&&!strcmp(m->path,n->path)&&!strcmp(m->name,n->name))appeared=true;
}

static int do_wait(const char*path,const char*name){
	static named target;
	target=(named){path,name};
	if(ipcbus_watch_names(bus,path,on_appear,&target)<0)return failed(path,errno);
	if(kind_at(path,name))return 0;
	if(!run(&appeared,timeout_ms))return 1;
	if(!appeared)fprintf(stderr,"busctl: %s/%s did not come in time\n",path,name);
	return appeared?0:1;
}

/* --------------------------------------------------------------- kernel */

static int do_stats(void){
	ipcbus_result res={.timeout_ms=timeout_ms};
	int r=0;
	if(ipcbus_call_method(bus,KERNEL_PATH,"Stats",NULL,&res)<0)return failed("Stats",errno);
	if(json)r=print_answer(res.value);
	else for(size_t i=0,n=ipcbus_view_count(res.value);i<n;i++){
		int64_t v=0;
		(void)ipcbus_view_int(ipcbus_view_at(res.value,i),&v);
		printf("%-12s %lld\n",ipcbus_view_key_at(res.value,i,NULL),(long long)v);
	}
	ipcbus_result_release(bus,&res);
	return r;
}

static int do_ping(long count){
	double total=0,least=0,most=0;
	for(long i=0;i<count;i++){
		ipcbus_result res={.timeout_ms=timeout_ms};
		struct timespec a,b;
		double ms;
		clock_gettime(CLOCK_MONOTONIC,&a);
		if(ipcbus_call_method(bus,BUS_PATH,"Ping",NULL,&res)<0)return failed("Ping",errno);
		clock_gettime(CLOCK_MONOTONIC,&b);
		ipcbus_result_release(bus,&res);
		ms=(double)(b.tv_sec-a.tv_sec)*1e3+(double)(b.tv_nsec-a.tv_nsec)/1e6;
		total+=ms;
		if(!i||ms<least)least=ms;
		if(ms>most)most=ms;
		if(!json)printf("answer from the kernel: %.3f ms\n",ms);
	}
	if(json)printf("{\"count\":%ld,\"min\":%.3f,\"avg\":%.3f,\"max\":%.3f}\n",count,least,total/(double)count,most);
	else printf("%ld calls, %.3f/%.3f/%.3f ms min/avg/max\n",count,least,total/(double)count,most);
	return 0;
}

static bool number(const char*s,long long*out){
	char*end;
	errno=0;
	*out=strtoll(s,&end,10);
	return *s&&!*end&&!errno;
}

static int do_policy(int argc,char**argv){
	ipcbus_result res={.timeout_ms=timeout_ms};
	long long uid,gid=-1;
	int ret=0;
	if(!argc||!strcmp(argv[0],"list")){
		if(argc>1)return 2;
		if(ipcbus_call_method(bus,KERNEL_PATH,"Policy",NULL,&res)<0)return failed("Policy",errno);
		if(json)ret=print_answer(res.value);
		else for(size_t i=0,n=ipcbus_view_count(res.value);i<n;i++){
			ipcbus_view r=ipcbus_view_at(res.value,i);
			ipcbus_view g=ipcbus_view_get(r,"gid");
			printf("%-32s uid %lld",string_of(r,"prefix"),(long long)int_of(r,"uid"));
			if(ipcbus_view_type(g)==IPCBUS_TYPE_INTEGER)printf(" gid %lld",(long long)int_of(r,"gid"));
			putchar('\n');
		}
		ipcbus_result_release(bus,&res);
		return ret;
	}
	if(!strcmp(argv[0],"set")&&(argc==3||argc==4)){
		if(!number(argv[2],&uid)||uid<0||(argc==4&&(!number(argv[3],&gid)||gid<0))){
			fprintf(stderr,"busctl: UID and GID are numbers\n");
			return 2;
		}
		return ipcbus_set_policy(bus,argv[1],(uid_t)uid,gid)<0?failed(argv[1],errno):0;
	}
	if(!strcmp(argv[0],"rm")&&argc==2)return ipcbus_remove_policy(bus,argv[1])<0?failed(argv[1],errno):0;
	return 2;
}

/* ---------------------------------------------------- objects of its own */

static int do_emit(const char*path,const char*name,const char*value){
	ipcbus_writer w;
	int ch,r;
	if(value&&(r=argument(&w,value)))return r;
	if(!value)ipcbus_writer_init(&w,NULL,0);
	if((ch=ipcbus_create_channel(bus,path,name))<0){
		ipcbus_writer_fini(&w);
		return failed(name,errno);
	}
	r=ipcbus_send_channel_writer(ch,&w);
	value_fds_close(&w);
	ipcbus_writer_fini(&w);
	ipcbus_close(ch);
	return r<0?failed(name,errno):0;
}

// what serve answers with, NULL to answer with what was sent
static const char*answer_text;

static int32_t on_serve(int b,ipcbus_call*call,const ipcbus_message*m,void*ud){
	ipcbus_writer w;
	(void)b;
	if(!call)return 0;
	on_message(b,0,m,ud);
	if(answer_text){
		if(argument(&w,answer_text))return -EINVAL;
	}else{
		ipcbus_writer_init(&w,NULL,0);
		if(ipcbus_view_type(m->value)!=IPCBUS_TYPE_INVALID)(void)ipcbus_write_view(&w,m->value);
	}
	(void)ipcbus_reply_writer(call,0,&w);
	// each answer opens them anew, so a caller after a caller would run it out of descriptors
	if(answer_text)value_fds_close(&w);
	ipcbus_writer_fini(&w);
	return 0;
}

static int do_serve(const char*path,const char*name,const char*value){
	static named target;
	ipcbus_writer w;
	// a bad answer is said now, not to each caller
	if(value){
		if(argument(&w,value))return 2;
		value_fds_close(&w);
		ipcbus_writer_fini(&w);
	}
	answer_text=value;
	target=(named){path,name};
	if(ipcbus_set_mode(bus,0700)<0||ipcbus_create_method(bus,path,name,on_serve,&target)<0)
		return failed(name,errno);
	return run(NULL,-1)?0:1;
}

/* ----------------------------------------------------------------- main */

int busctl_main(int argc,char**argv){
	char*args[16];
	int n=0,r;
	long long count=4;
	const char*cmd;
	bool self_test=false;
	// options anywhere, the rest in order
	for(int i=1;i<argc;i++){
		long long v;
		if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")){
			usage(stdout);
			return 0;
		}
		if(!strcmp(argv[i],"--json"))json=true;
		else if(!strcmp(argv[i],"--self-test"))self_test=true;
		else if(!strcmp(argv[i],"--shm-out")&&i+1<argc)value_shm_out=argv[++i];
		else if(!strcmp(argv[i],"--timeout")&&i+1<argc&&number(argv[i+1],&v)&&v>=-1&&v<=0x7fffffff){
			timeout_ms=(int)v;
			i++;
		}
		else if(!strcmp(argv[i],"-c")&&i+1<argc&&number(argv[i+1],&count)&&count>0)i++;
		else if(argv[i][0]=='-'&&argv[i][1]&&argv[i][1]!='{'&&!(argv[i][1]>='0'&&argv[i][1]<='9')){
			fprintf(stderr,"busctl: there is no option %s; busctl --help lists them\n",argv[i]);
			return 2;
		}else if(n<(int)(sizeof(args)/sizeof(*args)))args[n++]=argv[i];
		else{
			fprintf(stderr,"busctl: too many arguments\n");
			return 2;
		}
	}
	if(self_test)return busctl_selftest();
	if(!n){
		usage(stderr);
		return 2;
	}
	cmd=args[0];
	if((bus=ipcbus_create())<0){
		fprintf(stderr,"busctl: no IPCBUS: %s\n",strerror(errno));
		return 1;
	}
	if(timeout_ms)ipcbus_set_timeout(bus,timeout_ms);
	#define ARGS(lo,hi) (n-1>=(lo)&&n-1<=(hi))
	if(!strcmp(cmd,"list")&&ARGS(0,1))r=do_list(n>1?args[1]:"/",false);
	else if(!strcmp(cmd,"tree")&&ARGS(0,1))r=do_list(n>1?args[1]:"/",true);
	else if(!strcmp(cmd,"introspect")&&ARGS(1,1))r=do_introspect(args[1]);
	else if(!strcmp(cmd,"call")&&ARGS(2,3))r=do_call(args[1],args[2],n>3?args[3]:NULL,false);
	else if(!strcmp(cmd,"call-oneway")&&ARGS(2,3))r=do_call(args[1],args[2],n>3?args[3]:NULL,true);
	else if(!strcmp(cmd,"get")&&ARGS(2,2))r=do_get(args[1],args[2]);
	else if(!strcmp(cmd,"props")&&ARGS(1,1))r=do_props(args[1]);
	else if(!strcmp(cmd,"set")&&ARGS(3,3))r=do_set(args[1],args[2],args[3]);
	else if(!strcmp(cmd,"watch")&&ARGS(1,2))r=do_watch(args[1],n>2?args[2]:NULL);
	else if(!strcmp(cmd,"names")&&ARGS(0,1))r=do_names(n>1?args[1]:"/");
	else if(!strcmp(cmd,"monitor")&&ARGS(0,1))r=do_monitor(n>1?args[1]:"/");
	else if(!strcmp(cmd,"wait")&&ARGS(2,2))r=do_wait(args[1],args[2]);
	else if(!strcmp(cmd,"stats")&&ARGS(0,0))r=do_stats();
	else if(!strcmp(cmd,"ping")&&ARGS(0,0))r=do_ping((long)count);
	else if(!strcmp(cmd,"policy")&&ARGS(0,4))r=do_policy(n-1,args+1);
	else if(!strcmp(cmd,"emit")&&ARGS(2,3))r=do_emit(args[1],args[2],n>3?args[3]:NULL);
	else if(!strcmp(cmd,"serve")&&ARGS(2,3))r=do_serve(args[1],args[2],n>3?args[3]:NULL);
	else r=2;
	#undef ARGS
	if(r==2)fprintf(stderr,"busctl: %s cannot be run as given; busctl --help says how\n",cmd);
	/* A missing, extra or unwritten --shm-out file fails the command. */
	if(!r&&value_shm_finish()<0)r=1;
	ipcbus_destroy(bus);
	return r;
}
