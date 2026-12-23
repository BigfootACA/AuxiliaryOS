/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"script.h"
#include<aux-log.h>
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

enum{OBJECT_FILE=1,OBJECT_TIMER,OBJECT_SUB,OBJECT_CALL,OBJECT_SHM,OBJECT_NATIVE};
struct script_event{
	script_event*next;
	script_object*object;
	ipcbus_value*value;
};

void script_callback_ref(script_callback*c){ if(c)c->refs++; }
void script_callback_unref(script_callback*c){ if(c&&!--c->refs)c->release(c); }
int script_callback_invoke_result(
	script_callback*c,const ipcbus_value*value,ipcbus_value**result
){
	if(!c||!c->invoke_result){errno=ENOTSUP;return -1;}
	return c->invoke_result(c,value,result);
}
void script_object_ref(script_object*o){ if(o)o->refs++; }

static void object_close(script_object*o){
	if(o->fd>=0){
		if(o->kind==OBJECT_FILE||o->kind==OBJECT_SHM)close(o->fd);
		else if(o->kind==OBJECT_SUB||o->kind==OBJECT_CALL)ipcbus_close(o->fd);
		o->fd=-1;
	}
	o->active=false;
	script_callback*callback=o->callback;
	o->callback=NULL;
	script_callback_unref(callback);
	if(o->native&&o->native_release){
		void(*release)(void*)=o->native_release;
		void*data=o->native;
		o->native=NULL;
		o->native_release=NULL;
		release(data);
	}
	if(o->held){ o->held=false;script_object_unref(o); }
}

void script_object_unref(script_object*o){
	if(!o||--o->refs)return;
	script_object**p=&o->owner->objects;
	while(*p&&*p!=o)p=&(*p)->next;
	if(*p)*p=o->next;
	object_close(o);
	free(o);
}

void script_value_free(script_value*v){
	script_tree_free(v->value);
	script_object_unref(v->object);
	script_callback_unref(v->callback);
	*v=(script_value){0};
}

void script_result_discard(script_value*v){
	if(v->object)object_close(v->object);
	script_value_free(v);
}

bool script_serializable(const ipcbus_value*v,unsigned depth){
	ipcbus_type t=ipcbus_value_type(v);
	if(depth>SCRIPT_DEPTH||!t)return false;
	if(t==IPCBUS_TYPE_MAP||t==IPCBUS_TYPE_ARRAY)
		for(size_t i=0;i<ipcbus_value_count(v);i++)
			if(!script_serializable(script_tree_at(v,i),depth+1))return false;
	return true;
}

static int64_t now_ms(void){
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC,&t);
	return (int64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}

bool script_overdue(const script*s){ return s->deadline&&now_ms()>=s->deadline; }

const char*script_error_text(const script*s,int error){
	return s->deadline&&error==EDEADLK?
		"This call may wait, which this callback must not. Defer it with timer.after":strerror(error);
}

int script_callback_invoke_timed(
	script*s,script_callback*c,const ipcbus_value*value,ipcbus_value**result,int timeout_ms
){
	const int64_t outer=s->deadline,deadline=now_ms()+timeout_ms;
	int rc;
	s->deadline=outer&&outer<deadline?outer:deadline;
	rc=script_callback_invoke_result(c,value,result);
	if(script_overdue(s)){
		if(!rc&&result){ script_tree_free(*result);*result=NULL; }
		errno=ETIMEDOUT;rc=-1;
	}
	s->deadline=outer;
	return rc;
}

static script_object*object_new(script*s,int kind,int fd){
	script_object*o=calloc(1,sizeof(*o));
	if(!o)return NULL;
	*o=(script_object){.refs=1,.owner=s,.kind=kind,.fd=fd,.next=s->objects};
	s->objects=o;
	return o;
}

static int bus_open(script*s){
	if(s->bus<0)s->bus=ipcbus_create();
	return s->bus<0?-1:0;
}

ipcbus_value*script_object_value(script_object*o){
	if(o->fd<0||(o->kind!=OBJECT_FILE&&o->kind!=OBJECT_SHM)){ errno=EINVAL;return NULL; }
	int fd=fcntl(o->fd,F_DUPFD_CLOEXEC,0);
	if(fd<0)return NULL;
	ipcbus_value*v=o->kind==OBJECT_FILE?ipcbus_value_fd(fd):
		ipcbus_value_shm(fd,o->memory.offset,o->memory.size,o->memory.writable);
	if(!v)close(fd);
	return v;
}

script_object*script_object_import(script*s,const ipcbus_value*v){
	ipcbus_shm_ref ref={0};
	ipcbus_type t=ipcbus_value_type(v);
	if(t!=IPCBUS_TYPE_FD&&t!=IPCBUS_TYPE_SHM){ errno=EINVAL;return NULL; }
	int source=ipcbus_value_as_fd(v);
	if(t==IPCBUS_TYPE_SHM){
		ipcbus_value_as_shm(v,&ref);source=ref.fd;
		if(ref.offset>SIZE_MAX||ref.size>SIZE_MAX-ref.offset){ errno=EOVERFLOW;return NULL; }
	}
	int fd=fcntl(source,F_DUPFD_CLOEXEC,0);
	if(fd<0)return NULL;
	script_object*o=object_new(s,t==IPCBUS_TYPE_FD?OBJECT_FILE:OBJECT_SHM,fd);
	if(!o){ close(fd);return NULL; }
	o->memory=ref;o->memory.fd=fd;
	return o;
}

script_object*script_object_native(script*s,void*data,void(*release)(void*)){
	if(!s||!data){ errno=EINVAL;return NULL; }
	script_object*o=object_new(s,OBJECT_NATIVE,-1);
	if(!o)return NULL;
	o->native=data;
	o->native_release=release;
	return o;
}

void*script_object_native_data(script_object*o){
	if(!o||o->kind!=OBJECT_NATIVE||!o->native){ errno=EINVAL;return NULL; }
	return o->native;
}

static int queue_event(script_object*o,ipcbus_value*v){
	script*s=o->owner;
	script_event*e=calloc(1,sizeof(*e));
	if(!e||!v){ free(e);script_tree_free(v);s->failed=true;return -1; }
	script_object_ref(o);
	*e=(script_event){.object=o,.value=v};
	if(s->tail)s->tail->next=e;
	else s->head=e;
	s->tail=e;
	return 0;
}

static void bus_event(int bus,int handle,const ipcbus_message*m,void*data){
	script_object*o=data;
	ipcbus_value*v=ipcbus_value_map(),*payload;
	(void)bus;(void)handle;
	if(!v){ o->owner->failed=true;return; }
	payload=ipcbus_view_type(m->value)?script_tree_import(m->value):ipcbus_value_null();
	if(!payload||!script_serializable(payload,0)){
		script_tree_free(payload);
		payload=ipcbus_value_null();
		if(script_tree_set(v,"error",ipcbus_value_int(ENOTSUP))<0)goto fail_payload;
	}else if(script_tree_set(v,"error",ipcbus_value_int(m->error))<0)goto fail_payload;
	if(script_tree_set(v,"value",payload)<0)goto fail;
	if(script_tree_set(v,"type",ipcbus_value_int(m->type))<0||
	   script_tree_set(v,"status",ipcbus_value_int(m->status))<0||
	   script_tree_set(v,"lost",ipcbus_value_int(m->lost))<0)goto fail;
	if(o->kind==OBJECT_CALL){ o->fd=-1;o->active=false; }
	(void)queue_event(o,v);
	return;
fail_payload:
	script_tree_free(payload);
fail:
	script_tree_free(v);
	o->owner->failed=true;
}

static const char*text(const script_value*v){ return ipcbus_value_as_string(v->value,NULL); }
static int64_t integer(const script_value*v){ int64_t n=0;ipcbus_value_as_int(v->value,&n);return n; }

int script_write(const ipcbus_value*v,FILE*out){
	bool b;
	int64_t n;
	double d;
	size_t len;
	const void*p;
	switch(ipcbus_value_type(v)){
		case IPCBUS_TYPE_NULL:fputs("null",out);return 0;
		case IPCBUS_TYPE_BOOL:
			if(!ipcbus_value_as_bool(v,&b))return -1;
			fputs(b?"true":"false",out);return 0;
		case IPCBUS_TYPE_INTEGER:
			if(!ipcbus_value_as_int(v,&n))return -1;
			return fprintf(out,"%lld",(long long)n)<0? -1:0;
		case IPCBUS_TYPE_NUMBER:
			if(!ipcbus_value_as_number(v,&d))return -1;
			return fprintf(out,"%.17g",d)<0? -1:0;
		case IPCBUS_TYPE_STRING:p=ipcbus_value_as_string(v,&len);return fwrite(p,1,len,out)==len?0:-1;
		case IPCBUS_TYPE_ARRAY:case IPCBUS_TYPE_MAP:{
			bool array=ipcbus_value_type(v)==IPCBUS_TYPE_ARRAY;
			if(fputc(array?'[':'{',out)==EOF)return -1;
			for(size_t i=0;i<ipcbus_value_count(v);i++){
				if(i&&fputc(',',out)==EOF)return -1;
				if(!array&&fprintf(out,"%s:",ipcbus_value_key_at(v,i))<0)return -1;
				if(script_write(script_tree_at(v,i),out)<0)return -1;
			}
			return fputc(array?']':'}',out)==EOF? -1:0;
		}
		default:fputs("[native]",out);return 0;
	}
}

int script_print(const script_value*args,size_t n,FILE*out){
	for(size_t i=0;i<n;i++){
		if(i&&fputc(' ',out)==EOF)return -1;
		if(args[i].value&&script_write(args[i].value,out)<0)return -1;
	}
	return fputc('\n',out)==EOF? -1:0;
}

static int file_open(script*s,script_value*a,size_t argc,script_value*r){
	const char*mode=text(a+1);
	int flags,fd;
	(void)argc;
	if(!strcmp(mode,"r"))flags=O_RDONLY;
	else if(!strcmp(mode,"w"))flags=O_WRONLY|O_CREAT|O_TRUNC;
	else if(!strcmp(mode,"a"))flags=O_WRONLY|O_CREAT|O_APPEND;
	else{ errno=EINVAL;return -1; }
	if((fd=open(text(a),flags|O_CLOEXEC,0666))<0)return -1;
	if(!(r->object=object_new(s,OBJECT_FILE,fd))){ close(fd);return -1; }
	return 0;
}

static int file_read(script*s,script_value*a,size_t argc,script_value*r){
	script_object*o=a->object;
	int64_t n=integer(a+1);
	ssize_t got;
	void*buf;
	(void)s;
	(void)argc;
	if(o->kind!=OBJECT_FILE||o->fd<0){ errno=EBADF;return -1; }
	if(n<0||n>16*1024*1024){ errno=EINVAL;return -1; }
	if(!(buf=malloc(n?n:1)))return -1;
	do got=read(o->fd,buf,n);while(got<0&&errno==EINTR);
	if(got>=0)r->value=ipcbus_value_blob(buf,got);
	free(buf);
	return got<0?-1:0;
}

static int file_write(script*s,script_value*a,size_t argc,script_value*r){
	script_object*o=a->object;
	size_t n,done=0;
	const void*buf=ipcbus_value_as_blob(a[1].value,&n);
	(void)s;
	(void)argc;
	if(o->kind!=OBJECT_FILE||o->fd<0){ errno=EBADF;return -1; }
	if(!buf)buf=ipcbus_value_as_string(a[1].value,&n);
	if(!buf){ errno=EINVAL;return -1; }
	while(done<n){
		ssize_t w=write(o->fd,(const char*)buf+done,n-done);
		if(w<0&&errno==EINTR)continue;
		if(w<=0){ if(!w)errno=EIO;return -1; }
		done+=w;
	}
	r->value=ipcbus_value_int(done);
	return 0;
}

static int shm_create(script*s,script_value*a,size_t argc,script_value*r){
	int64_t size=integer(a);
	void*addr;
	(void)argc;
	if(size<=0||size>16*1024*1024){ errno=EINVAL;return -1; }
	int fd=ipcbus_shm_create("script",size,&addr);
	if(fd<0)return -1;
	ipcbus_shm_ref ref={.fd=fd,.size=size,.writable=true};
	ipcbus_shm_unmap(&ref,addr);
	if(!(r->object=object_new(s,OBJECT_SHM,fd))){ close(fd);return -1; }
	r->object->memory=ref;
	return 0;
}

static int shm_read(script*s,script_value*a,size_t argc,script_value*r){
	script_object*o=a->object;
	void*addr;
	(void)s;
	(void)argc;
	if(o->kind!=OBJECT_SHM||o->fd<0){ errno=EBADF;return -1; }
	if(o->memory.size>16*1024*1024){ errno=EFBIG;return -1; }
	if(!o->memory.size){ r->value=ipcbus_value_blob(NULL,0);return 0; }
	if(ipcbus_shm_map(&o->memory,false,&addr)<0)return -1;
	r->value=ipcbus_value_blob(addr,o->memory.size);
	ipcbus_shm_unmap(&o->memory,addr);
	return 0;
}

static int shm_write(script*s,script_value*a,size_t argc,script_value*r){
	script_object*o=a->object;
	size_t size;
	const void*data=ipcbus_value_as_blob(a[1].value,&size);
	void*addr;
	(void)s;
	(void)argc;
	if(!data)data=ipcbus_value_as_string(a[1].value,&size);
	if(!data){ errno=EINVAL;return -1; }
	if(o->kind!=OBJECT_SHM||o->fd<0){ errno=EBADF;return -1; }
	if(size>o->memory.size){ errno=EFBIG;return -1; }
	if(!o->memory.writable){ errno=EACCES;return -1; }
	if(size){
		if(ipcbus_shm_map(&o->memory,true,&addr)<0)return -1;
		memcpy(addr,data,size);ipcbus_shm_unmap(&o->memory,addr);
	}
	r->value=ipcbus_value_int(size);
	return 0;
}

static int resource_close(script*s,script_value*a,size_t argc,script_value*r){
	(void)s;(void)argc;(void)r;
	object_close(a->object);
	return 0;
}

static int process_spawn(script*s,script_value*a,size_t argc,script_value*r){
	size_t n=ipcbus_value_count(a->value);
	char**argv;
	pid_t pid;
	(void)s;
	(void)argc;
	if(!n||n>128){ errno=EINVAL;return -1; }
	if(!(argv=calloc(n+1,sizeof(*argv))))return -1;
	for(size_t i=0;i<n;i++){
		ipcbus_value*v=ipcbus_value_at(a->value,i);
		size_t len;
		const char*p=ipcbus_value_as_string(v,&len);
		if(!p||strlen(p)!=len){ free(argv);errno=EINVAL;return -1; }
		argv[i]=(char*)p;
	}
	pid=fork();
	if(!pid){ execvp(argv[0],argv);_exit(127); }
	free(argv);
	if(pid<0)return -1;
	r->value=ipcbus_value_int(pid);
	return 0;
}

static int process_wait(script*s,script_value*a,size_t argc,script_value*r){
	int64_t pid=integer(a);
	int status;
	pid_t p;
	(void)s;
	(void)argc;
	if(pid<=0||pid>INT_MAX){ errno=EINVAL;return -1; }
	do p=waitpid(pid,&status,0);while(p<0&&errno==EINTR);
	if(p<0)return -1;
	r->value=ipcbus_value_int(WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status));
	return 0;
}

static int timer_start(script*s,script_value*a,size_t argc,script_value*r){
	int64_t ms=integer(a);
	(void)argc;
	r->object = script_timer_create(s, ms, a[1].callback);
	return r->object ? 0 : -1;
}

script_object *script_timer_create(script *s, int64_t ms, script_callback *cb)
{
	script_object *o;
	unsigned active = 0;

	if (!s || !cb || ms < 0 || ms > INT_MAX) {
		errno = EINVAL;
		return NULL;
	}
	if (s->restricted) {
		for (script_object *it = s->objects; it; it = it->next) {
			if (it->kind == OBJECT_TIMER && it->active)
				active++;
		}
		if (active >= 32U) {
			errno = E2BIG;
			return NULL;
		}
	}
	o = object_new(s, OBJECT_TIMER, -1);
	if (!o)
		return NULL;
	o->due = now_ms() + ms;
	o->active = true;
	o->callback = cb;
	script_callback_ref(o->callback);
	o->held = true;
	script_object_ref(o);
	return o;
}

void script_timer_cancel(script_object *o)
{
	if (!o || o->kind != OBJECT_TIMER)
		return;
	object_close(o);
}

int64_t script_next_due(const script *s)
{
	int64_t due = -1;

	if (s->head)
		return 0;
	for (const script_object *o = s->objects; o; o = o->next)
		if (o->kind == OBJECT_TIMER && o->active && (due < 0 || o->due < due))
			due = o->due;
	return due;
}

static int log_write(script*s,script_value*a,size_t argc,script_value*r){
	int64_t level=integer(a);
	(void)s;(void)argc;(void)r;
	if(level<0||level>AUX_LOG_VERBOSE){ errno=EINVAL;return -1; }
	return aux_log(level,text(a+1),"%s",text(a+2));
}

static int buffer_new(script*s,script_value*a,size_t argc,script_value*r){
	size_t n;
	const char*p=ipcbus_value_as_string(a->value,&n);
	(void)s;
	(void)argc;
	if(!p)p=ipcbus_value_as_blob(a->value,&n);
	if(!p){ errno=EINVAL;return -1; }
	r->value=ipcbus_value_blob(p,n);
	return 0;
}

static int buffer_text(script*s,script_value*a,size_t argc,script_value*r){
	size_t n;
	const void*p=ipcbus_value_as_blob(a->value,&n);
	(void)s;
	(void)argc;
	if(!p){ errno=EINVAL;return -1; }
	r->value=ipcbus_value_stringn(p,n);
	if(!r->value){ if(!errno)errno=EILSEQ;return -1; }
	return 0;
}

static int value_echo(script*s,script_value*a,size_t argc,script_value*r){
	(void)s;(void)argc;
	r->value=a->value;a->value=NULL;
	return 0;
}

static int print_line(script*s,script_value*a,size_t argc,script_value*r){
	(void)s;(void)argc;(void)r;
	return script_print(a,1,stdout);
}

static int result_copy(script*s,ipcbus_result*res,script_value*r){
	r->value=ipcbus_view_type(res->value)?script_tree_import(res->value):ipcbus_value_null();
	int status=res->status;
	bool bad=res->flags&IPCBUS_MSGF_ERROR;
	ipcbus_result_release(s->bus,res);
	if(status<0||bad){ errno=status<0&&status>=-4095?-status:EIO;return -1; }
	if(!r->value)return -1;
	if(!script_serializable(r->value,0)){ errno=ENOTSUP;return -1; }
	return 0;
}

static int bus_call(script*s,script_value*a,size_t argc,script_value*r){
	ipcbus_result res={0};
	(void)argc;
	if(bus_open(s)<0||ipcbus_call_method(s->bus,text(a),text(a+1),a[2].value,&res)<0)return -1;
	return result_copy(s,&res,r);
}

static int bus_get(script*s,script_value*a,size_t argc,script_value*r){
	ipcbus_result res={0};
	(void)argc;
	if(bus_open(s)<0||ipcbus_read_property(s->bus,text(a),text(a+1),&res)<0)return -1;
	return result_copy(s,&res,r);
}

static int bus_set(script*s,script_value*a,size_t argc,script_value*r){
	(void)argc;(void)r;
	if(bus_open(s)<0)return -1;
	return ipcbus_write_property(s->bus,text(a),text(a+1),a[2].value);
}

static int bus_list(script*s,script_value*a,size_t argc,script_value*r){
	ipcbus_result res={0};
	(void)argc;
	if(bus_open(s)<0||ipcbus_list(s->bus,text(a),&res)<0)return -1;
	return result_copy(s,&res,r);
}

static int bus_timeout(script*s,script_value*a,size_t argc,script_value*r){
	int64_t ms=integer(a);
	(void)argc;(void)r;
	if(ms<-1||ms>INT_MAX){ errno=EINVAL;return -1; }
	if(bus_open(s)<0)return -1;
	ipcbus_set_timeout(s->bus,ms);
	return 0;
}

static int bus_async(script*s,script_value*a,size_t argc,script_value*r,int kind){
	int fd;
	(void)argc;
	if(bus_open(s)<0||!(r->object=object_new(s,kind==2?OBJECT_CALL:OBJECT_SUB,-1)))return -1;
	script_object*o=r->object;
	o->callback=a[kind==2?3:2].callback;
	script_callback_ref(o->callback);
	if(kind==2)fd=ipcbus_call_method_async(s->bus,text(a),text(a+1),a[2].value,0,bus_event,o);
	else if(kind==1)fd=ipcbus_watch_property(s->bus,text(a),text(a+1),bus_event,o);
	else fd=ipcbus_subscribe(s->bus,text(a),text(a+1),bus_event,o);
	if(fd<0)return -1;
	o->fd=fd;o->active=true;
	o->held=true;script_object_ref(o);
	return 0;
}
static int bus_subscribe(script*s,script_value*a,size_t argc,script_value*r){
	return bus_async(s,a,argc,r,0);
}
static int bus_watch(script*s,script_value*a,size_t argc,script_value*r){
	return bus_async(s,a,argc,r,1);
}
static int bus_call_async(script*s,script_value*a,size_t argc,script_value*r){
	return bus_async(s,a,argc,r,2);
}

static int config_get(script*s,script_value*a,size_t argc,script_value*r){
	(void)argc;
	if(bus_open(s)<0)return -1;
	return conf_get(s->bus,CONF_NAMESPACE_SYSTEM,text(a),&r->value);
}
static int config_set(script*s,script_value*a,size_t argc,script_value*r){
	(void)argc;(void)r;
	if(bus_open(s)<0)return -1;
	return conf_set(s->bus,CONF_NAMESPACE_SYSTEM,text(a),a[1].value);
}
static int config_delete(script*s,script_value*a,size_t argc,script_value*r){
	(void)argc;(void)r;
	if(bus_open(s)<0)return -1;
	return conf_delete(s->bus,CONF_NAMESPACE_SYSTEM,text(a));
}

#ifdef SCRIPT_TEST
typedef struct script_test_state{
	script*owner;
	bool fail_wrap,fail_alloc;
	unsigned wrap_failures;
	struct script_test_state*next;
}script_test_state;

static script_test_state*test_states;

static script_test_state*test_state(script*s,bool create){
	script_test_state*state;
	for(state=test_states;state;state=state->next)
		if(state->owner==s)return state;
	if(!create||!(state=calloc(1,sizeof(*state))))return NULL;
	state->owner=s;state->next=test_states;test_states=state;
	return state;
}

bool script_test_fail_alloc(script*s){
	script_test_state*state=test_state(s,false);
	return state&&state->fail_alloc;
}

void script_test_set_fail_alloc(script*s,bool fail){
	script_test_state*state=test_state(s,true);
	if(state)state->fail_alloc=fail;
}

void script_test_set_fail_wrap(script*s,bool fail){
	script_test_state*state=test_state(s,true);
	if(state)state->fail_wrap=fail;
}

unsigned script_test_wrap_failures(script*s){
	script_test_state*state=test_state(s,false);
	return state?state->wrap_failures:0;
}

void script_test_discard(script*s){
	script_test_state**link=&test_states,*state;
	while((state=*link))
		if(state->owner==s){
			*link=state->next;free(state);return;
		}else link=&state->next;
}

bool script_test_wrap(script*s){
	script_test_state*state=test_state(s,false);
	if(!state||!state->fail_wrap)return false;
	state->fail_wrap=false;state->wrap_failures++;
	return true;
}
static int test_wrap_fail(script*s,script_value*a,size_t argc,script_value*r){
	(void)a;(void)argc;(void)r;script_test_set_fail_wrap(s,true);return 0;
}
static int test_wrap_count(script*s,script_value*a,size_t argc,script_value*r){
	(void)a;(void)argc;r->value=ipcbus_value_int(script_test_wrap_failures(s));return 0;
}
#endif

static const script_api echo_api={"echo","v",'v',value_echo};
static const script_api print_api={"print","v",'-',print_line};
static const script_api buffer_api={"buffer","v",'v',buffer_new};
static const script_api text_api={"text","v",'v',buffer_text};
static const script_api file_open_api={"file.open","!ss",'o',file_open};
static const script_api file_read_api={"file.read","!oi",'v',file_read};
static const script_api file_write_api={"file.write","!ov",'v',file_write};
static const script_api shm_create_api={"shm.create","i",'o',shm_create};
static const script_api shm_read_api={"shm.read","o",'v',shm_read};
static const script_api shm_write_api={"shm.write","ov",'v',shm_write};
static const script_api close_api={"close","o",'-',resource_close};
static const script_api process_spawn_api={"process.spawn","a",'v',process_spawn};
static const script_api process_wait_api={"process.wait","!i",'v',process_wait};
static const script_api timer_api={"timer","ic",'o',timer_start};
static const script_api log_api={"log","iss",'-',log_write};
static const script_api bus_call_api={"bus.call","!ssv",'v',bus_call};
static const script_api bus_call_async_api={"bus.call_async","ssvc",'o',bus_call_async};
static const script_api bus_get_api={"bus.get","!ss",'v',bus_get};
static const script_api bus_set_api={"bus.set","!ssv",'-',bus_set};
static const script_api bus_list_api={"bus.list","s",'v',bus_list};
static const script_api bus_timeout_api={"bus.timeout","i",'-',bus_timeout};
static const script_api bus_subscribe_api={"bus.subscribe","ssc",'o',bus_subscribe};
static const script_api bus_watch_api={"bus.watch","ssc",'o',bus_watch};
static const script_api conf_get_api={"conf.get","!s",'v',config_get};
static const script_api conf_set_api={"conf.set","!sv",'-',config_set};
static const script_api conf_delete_api={"conf.delete","!s",'-',config_delete};
REGISTER_SCRIPT_API(echo,echo_api);
REGISTER_SCRIPT_API(print,print_api);
REGISTER_SCRIPT_API(buffer,buffer_api);
REGISTER_SCRIPT_API(text,text_api);
REGISTER_SCRIPT_API(file_open,file_open_api);
REGISTER_SCRIPT_API(file_read,file_read_api);
REGISTER_SCRIPT_API(file_write,file_write_api);
REGISTER_SCRIPT_API(shm_create,shm_create_api);
REGISTER_SCRIPT_API(shm_read,shm_read_api);
REGISTER_SCRIPT_API(shm_write,shm_write_api);
REGISTER_SCRIPT_API(close,close_api);
REGISTER_SCRIPT_API(process_spawn,process_spawn_api);
REGISTER_SCRIPT_API(process_wait,process_wait_api);
REGISTER_SCRIPT_API(timer,timer_api);
REGISTER_SCRIPT_API(log,log_api);
REGISTER_SCRIPT_API(bus_call,bus_call_api);
REGISTER_SCRIPT_API(bus_call_async,bus_call_async_api);
REGISTER_SCRIPT_API(bus_get,bus_get_api);
REGISTER_SCRIPT_API(bus_set,bus_set_api);
REGISTER_SCRIPT_API(bus_list,bus_list_api);
REGISTER_SCRIPT_API(bus_timeout,bus_timeout_api);
REGISTER_SCRIPT_API(bus_subscribe,bus_subscribe_api);
REGISTER_SCRIPT_API(bus_watch,bus_watch_api);
REGISTER_SCRIPT_API(conf_get,conf_get_api);
REGISTER_SCRIPT_API(conf_set,conf_set_api);
REGISTER_SCRIPT_API(conf_delete,conf_delete_api);
#ifdef SCRIPT_TEST
static const script_api test_wrap_fail_api={"test.wrap_fail","",'-',test_wrap_fail};
static const script_api test_wrap_count_api={"test.wrap_count","",'v',test_wrap_count};
REGISTER_SCRIPT_API(test_wrap_fail,test_wrap_fail_api);
REGISTER_SCRIPT_API(test_wrap_count,test_wrap_count_api);
#endif

static const script_api*api_find(const char*name){
	USER_INITDATA_FOREACH(USER_INITDATA_SCRIPT_API,item){
		const script_api*api=item->value;
		if(!strcmp(api->name,name))return api;
	}
	return NULL;
}

static bool api_arity(const char*args,size_t n,size_t*required){
	size_t length=strlen(args);
	bool optional=length&&args[length-1]=='?';
	size_t maximum=optional?length-1U:length;
	size_t minimum=optional&&maximum?maximum-1U:maximum;
	if(required)*required=minimum;
	return n>=minimum&&n<=maximum;
}

static int api_args(script*s,const char*args,size_t n,script_value*a){
	for(size_t j=0;j<n;j++){
		char type=args[j];
		size_t len=0;
		const char*p=text(a+j);
		if(p)ipcbus_value_as_string(a[j].value,&len);
		if((type=='s'&&(!p||strlen(p)!=len))||
		   (type=='i'&&ipcbus_value_type(a[j].value)!=IPCBUS_TYPE_INTEGER)||
		   (type=='b'&&ipcbus_value_type(a[j].value)!=IPCBUS_TYPE_BOOL)||
		   (type=='a'&&ipcbus_value_type(a[j].value)!=IPCBUS_TYPE_ARRAY)||
		   (type=='o'&&(!a[j].object||a[j].object->owner!=s))||
		   (type=='c'&&!a[j].callback)||(type=='v'&&!a[j].value)||
		   (type=='f'&&!a[j].callback&&ipcbus_value_type(a[j].value)!=IPCBUS_TYPE_NULL)){
			errno=EINVAL;return -1;
		}
	}
	return 0;
}

static int api_invoke(
	script*s,const script_api*api,size_t n,script_value*a,script_value*r
){
	const bool waits=*api->args=='!';
	const char*args=api->args+waits;
	size_t required;
	if(!api_arity(args,n,&required)){ errno=EINVAL;return -1; }
	if(api_args(s,args,n,a)<0)return -1;
	/* Nothing could stop it at the deadline. */
	if(waits&&s->deadline){ errno=EDEADLK;return -1; }
	errno=0;
	if(api->call(s,a,n,r)<0){
		int error=errno?errno:ENOMEM;
		script_result_discard(r);errno=error;return -1;
	}
	if(api->result=='-')r->value=ipcbus_value_null();
	if(!r->value&&!r->object){ errno=ENOMEM;return -1; }
	return 0;
}

int script_call(script*s,const char*name,size_t n,script_value*a,script_value*r){
	const script_api*api;
	void *saved_data;
	int rc;
	*r=(script_value){0};
	if(!s->restricted){
		api=api_find(name);
		if(api)return api_invoke(s,api,n,a,r);
	}
	for(size_t i=0;i<s->app_api_count;i++)if(!strcmp(s->app_apis[i].name,name)){
		saved_data = s->call_data;
		s->call_data = s->app_data;
		rc = api_invoke(s, &s->app_apis[i], n, a, r);
		s->call_data = saved_data;
		return rc;
	}
	for (size_t g = 0; g < s->extra_api_count; g++) {
		const script_api_group *grp = &s->extra_apis[g];

		for (size_t i = 0; i < grp->count; i++) {
			if (!strcmp(grp->apis[i].name, name)) {
				saved_data = s->call_data;
				s->call_data = grp->data;
				rc = api_invoke(s, &grp->apis[i], n, a, r);
				s->call_data = saved_data;
				return rc;
			}
		}
	}
	if(s->restricted&&api_find(name)){errno=EPERM;return -1;}
	errno=ENOSYS;
	return -1;
}

int script_import(script*s,const char*path){
	if(!s||!s->import_script||!path){errno=ENOSYS;return -1;}
	return s->import_script(s,path,s->import_data);
}

void script_set_app_apis(script*s,const script_api*apis,size_t count,void*data){
	s->app_apis=apis;
	s->app_api_count=apis?count:0;
	s->app_data=data;
	if (!apis)
		s->extra_api_count = 0;
}

int script_add_app_apis(
	script *s, const script_api *apis, size_t count, void *data
)
{
	if (!s || !apis || !count) {
		errno = EINVAL;
		return -1;
	}
	if (s->extra_api_count >= SCRIPT_API_GROUPS_MAX) {
		errno = ENOSPC;
		return -1;
	}
	s->extra_apis[s->extra_api_count++] = (script_api_group) {
		.apis = apis,
		.count = count,
		.data = data,
	};
	return 0;
}

void script_clear_extra_apis(script *s)
{
	if (s)
		s->extra_api_count = 0;
}

void script_set_restricted(script*s,bool restricted){ s->restricted=restricted; }
void*script_app_data(script*s){ return s->app_data; }
void *script_call_data(script *s)
{
	if (!s)
		return NULL;
	return s->call_data ? s->call_data : s->app_data;
}

const script_backend*script_backend_find(const char*name){
	if(!name)return NULL;
	USER_INITDATA_FOREACH(USER_INITDATA_SCRIPT_BACKEND,item){
		const script_backend*backend=item->value;
		for(size_t i=0;i<backend->alias_count;i++)
			if(!strcmp(name,backend->aliases[i]))return backend;
	}
	return NULL;
}

static int script_run_step(
	script*s,const script_engine*engine,int timeout_ms,size_t max_events,bool*idle
){
	int timeout=timeout_ms;
	bool active=false;
	size_t handled=0;
	*idle=false;
	if(engine->jobs&&engine->jobs(s)<0){ s->failed=true;return -1; }
	int64_t now=now_ms();
	for(script_object*o=s->objects;o;o=o->next)if(o->active){
		active=true;
		if(o->kind==OBJECT_TIMER){
			int64_t left=o->due-now;
			if(left<=0){ o->active=false;queue_event(o,ipcbus_value_null()); }
			else if(timeout<0||left<timeout)timeout=(int)left;
		}
	}
	while(s->head&&(!max_events||handled<max_events)){
		script_event*e=s->head;
		script_object*o=e->object;
		s->head=e->next;
		if(!s->head)s->tail=NULL;
		if(o->callback){
			script_callback*c=o->callback;
			script_callback_ref(c);
			if(c->invoke(c,e->value)<0)s->failed=true;
			script_callback_unref(c);
			if(o->kind==OBJECT_TIMER||o->kind==OBJECT_CALL)object_close(o);
		}
		script_tree_free(e->value);script_object_unref(o);free(e);
		handled++;
	}
	if(s->failed)return -1;
	/* Dispatching can change the timers and poll state, and leave jobs a host would not know of. */
	if(handled){
		if(engine->jobs&&engine->jobs(s)<0){ s->failed=true;return -1; }
		return 0;
	}
	if(s->head)return 0;
	if(!active){ *idle=true;return 0; }
	if(s->bus>=0){
		int bus_timeout=ipcbus_timeout(s->bus);
		if(bus_timeout>=0&&(timeout<0||bus_timeout<timeout))timeout=bus_timeout;
	}
	struct pollfd p[2]={{.fd=s->bus,.events=POLLIN},
		{.fd=s->interactive?STDIN_FILENO:-1,.events=POLLIN}};
	if(poll(p,2,timeout)<0&&errno!=EINTR){ s->failed=true;return -1; }
	if(s->bus>=0&&ipcbus_poll(s->bus,0)<0&&errno!=EINTR){ s->failed=true;return -1; }
	if(s->interactive&&(p[1].revents&(POLLIN|POLLHUP|POLLERR)))*idle=true;
	return 0;
}

int script_step(script*s,const script_engine*engine,int timeout_ms,size_t max_events){
	bool idle;
	if(s->running){ errno=EBUSY;return -1; }
	s->running=true;
	int rc=script_run_step(s,engine,timeout_ms,max_events,&idle);
	s->running=false;
	return rc;
}

int script_loop(script*s,const script_engine*engine){
	if(s->running){ errno=EBUSY;return -1; }
	s->running=true;
	while(!s->failed){
		bool idle;
		if(script_run_step(s,engine,-1,SIZE_MAX,&idle)<0)break;
		if(idle)break;
	}
	s->running=false;
	return s->failed?-1:0;
}

void script_shutdown(script*s){
	/* Closing one may free it and others with it, so each search starts at the head. */
	for(;;){
		script_object*o=s->objects;
		while(o&&o->fd<0&&!o->callback&&!o->held&&!o->native)o=o->next;
		if(!o)break;
		script_object_ref(o);
		object_close(o);
		script_object_unref(o);
	}
	while(s->head){
		script_event*e=s->head;
		s->head=e->next;
		script_tree_free(e->value);script_object_unref(e->object);free(e);
	}
	s->tail=NULL;
	if(s->bus>=0)ipcbus_destroy(s->bus);
	s->bus=-1;
#ifdef SCRIPT_TEST
	script_test_discard(s);
#endif
}
