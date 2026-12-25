/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<unistd.h>
#include<assert.h>
#include<errno.h>
#include<stdio.h>
#include<stdbool.h>

static unsigned attempt,fail_at,live;
static int injected_error;
static void*allocations[4096];
static size_t sizes[4096];
static bool fault(void){
	if(!fail_at||++attempt!=fail_at)return false;
	injected_error=ENOMEM;return true;
}
static void remember(void*p,size_t n){
	if(!p)return;
	for(unsigned i=0;i<4096;i++)if(!allocations[i]){ allocations[i]=p,sizes[i]=n;live++;return; }
	abort();
}
/* What is freed is overwritten, so reading it afterwards does not pass by luck. */
static void forget(void*p){
	if(!p)return;
	for(unsigned i=0;i<4096;i++)if(allocations[i]==p){ memset(p,0xa5,sizes[i]);allocations[i]=NULL;live--;return; }
	abort();
}
static void*test_malloc(size_t n){
	if(fault()){ errno=ENOMEM;return NULL; }
	void*p=malloc(n);remember(p,n);return p;
}
static void*test_calloc(size_t n,size_t size){
	if(fault()){ errno=ENOMEM;return NULL; }
	void*p=calloc(n,size);remember(p,n*size);return p;
}
static void*test_realloc(void*p,size_t n){
	if(fault()){ errno=ENOMEM;return NULL; }
	unsigned slot=4096;
	if(p){
		for(unsigned i=0;i<4096;i++)if(allocations[i]==p){ slot=i;break; }
		assert(slot<4096);
	}
	void*q=realloc(p,n);
	if(q||!n){
		if(slot<4096){ allocations[slot]=NULL;live--; }
		remember(q,n);
	}
	return q;
}
static void test_free(void*p){ forget(p);free(p); }
static int test_fcntl(int fd,int command,int value){
	if(command==F_DUPFD_CLOEXEC&&fault()){ injected_error=EMFILE;errno=EMFILE;return -1; }
	return fcntl(fd,command,value);
}
#define malloc test_malloc
#define calloc test_calloc
#define realloc test_realloc
#define free test_free
#define fcntl test_fcntl
#include"../../../libc/extend/ipcbus-value.c"
#include"../backend.c"
#include"../value.c"
#include"../c.c"
#undef malloc
#undef calloc
#undef realloc
#undef free
#undef fcntl

static unsigned calls,released,depth;
static int callback(sys_context*c,sys_value*event,void*data){
	(void)data;
	fail_at=0;
	calls++;
	assert(!c_retain(c,event)&&!c_drop(c,event));
	sys_value*out=NULL;
	assert(!c_call(c,"echo",1,&event,&out));
	assert(!c_drop(c,out));
	if(!depth){
		depth++;
		sys_value*cb=c_callback_new(c,callback,NULL,NULL);
		assert(cb&&!c_invoke(cb->value.callback,event->value.value));
		assert(!c_drop(c,cb));depth--;
	}
	return 0;
}
static void release(void*data){ (void)data;released++; }
static int lowest_fd(void){
	int fd=fcntl(0,F_DUPFD_CLOEXEC,0);
	assert(fd>=0);close(fd);return fd;
}

static bool exercise(unsigned op,unsigned failure){
	int first_fd=lowest_fd();
	script s={.bus=-1};
	sys_context*c=test_calloc(1,sizeof(*c));c->owner=&s;s.engine=c;
	sys_value*file=NULL,*array=c_array(c),*map=c_map(c),*number=c_int(c,7);
	sys_value*path=c_string(c,"/tmp/script-ownership",21),*mode=c_string(c,"w",1),*out=NULL;
	sys_value*args[]={path,mode};
	assert(!c_call(c,"file.open",2,args,&file));
	assert(!c_append(c,array,file)&&!c_set(c,map,"fd",file));
	while(c_count(c,array)<8)assert(!c_append(c,array,number));
	assert(!c_set(c,map,"one",number)&&!c_set(c,map,"two",number)&&!c_set(c,map,"three",number));
	sys_value*cb=c_callback_new(c,callback,NULL,release),*zero=c_int(c,0);
	assert(array&&map&&number&&file&&cb&&zero);
	unsigned old_release=released,old_calls=calls;
	attempt=0;fail_at=failure;injected_error=0;errno=EBUSY;
	int rc=0;
	switch(op){
		case 0:out=c_null(c);break;
		case 1:out=c_string(c,"text",4);break;
		case 2:out=c_buffer(c,"a\0b",3);break;
		case 3:out=c_at(c,array,0);break;
		case 4:out=c_get(c,map,"fd");break;
		case 5:out=c_callback_new(c,callback,NULL,release);break;
		case 6:rc=c_append(c,array,file);break;
		case 7:rc=c_set(c,map,"new",file);break;
		case 8:rc=c_set(c,map,"fd",file);break;
		case 9:rc=c_call(c,"echo",1,&file,&out);break;
		case 10:rc=c_call(c,"file.open",2,args,&out);break;
		case 11:{ sys_value*a[]={zero,cb};rc=c_call(c,"timer",2,a,&out);break; }
		case 12:rc=c_invoke(cb->value.callback,map->value.value);break;
		case 13:rc=c_call(c,"missing",1,&file,&out);break;
		case 14:rc=c_call(c,"file.open",1,&file,&out);break;
		case 15:{ sys_value*a[]={file,mode};rc=c_call(c,"file.open",2,a,&out);break; }
		case 16:{ sys_value*a[]={file,number};rc=c_call(c,"file.read",2,a,&out);break; }
		case 17:{ sys_value*a[]={file,NULL};rc=c_call(c,"file.read",2,a,&out);break; }
		case 18:out=c_value(c,script_object_value(file->value.object));break;
		case 19:{
			int fd=test_fcntl(file->value.object->fd,F_DUPFD_CLOEXEC,0);
			ipcbus_value*value=fd<0?NULL:ipcbus_value_shm(fd,0,1,true);
			if(fd>=0&&!value)close(fd);
			out=c_value(c,value);break;
		}
		default:abort();
	}
	bool hit=attempt>=failure;
	fail_at=0;
	if(hit){
		if(op<=5||op>=18)assert(!out&&(errno==ENOMEM||errno==EMFILE));
		else assert(rc==(op==12?-1:-injected_error)&&!out);
		if(op==5)assert(released==old_release);
		if(op==12)assert(calls==old_calls);
	}else if(op>=13&&op<=17)assert(rc<0&&!out);
	else if(op<=5||op>=18)assert(out);
	else assert(!rc);
	if((op==7||op==8)&&hit){
		assert(c_count(c,map)==4);
		assert(fcntl(ipcbus_value_as_fd(ipcbus_value_get(map->value.value,"fd")),F_GETFD)>=0);
	}
	assert(fcntl(file->value.object->fd,F_GETFD)>=0);
	script_shutdown(&s);c_destroy(&s);
	assert(!s.objects&&!live&&lowest_fd()==first_fd);
	return hit;
}

typedef struct teardown{ sys_context*context;sys_value*value; }teardown;
static void teardown_release(void*data){
	teardown*t=data;
	sys_context*c=t->context;
	assert(c->destroying&&c_type(c,t->value)==SYS_NULL);
	sys_value*out=t->value;
	assert(c_call(c,"echo",1,&t->value,&out)==-EINVAL&&!out);
	assert(!c_int(c,1)&&errno==EINVAL);
	assert(!c_drop(c,t->value));
}

static void lifetime(void){
	script s={.bus=-1};
	sys_context*c=test_calloc(1,sizeof(*c));c->owner=&s;s.engine=c;
	sys_value*v=c_int(c,1);
	assert(!c_retain(c,v)&&!c_drop(c,v)&&c_type(c,v)==SYS_INTEGER);
	assert(!c_drop(c,v)&&c_drop(c,v)==-EINVAL&&c_retain(c,v)==-EINVAL);
	sys_context other={0};v=c_null(c);
	assert(c_type(&other,v)==SYS_INVALID&&c_drop(&other,v)==-EINVAL);
	sys_value*out=v;
	assert(c_call(c,"echo",0,NULL,&out)==-EINVAL&&!out);
	c->destroying=true;
	assert(!c_null(c)&&errno==EINVAL);
	assert(c_call(c,"echo",1,&v,&out)==-EINVAL&&!out);
	assert(c_type(c,v)==SYS_NULL&&!c_drop(c,v));
	c->destroying=false;
	teardown data={c,c_null(c)};
	assert(data.value&&c_callback_new(c,callback,&data,teardown_release));
	c_destroy(&s);assert(!live);
}

/* Timers nobody kept a handle of are freed as the script closes them. */
static void discarded(void){
	script s={.bus=-1};
	sys_context*c=test_calloc(1,sizeof(*c));c->owner=&s;s.engine=c;
	sys_value*delay=c_int(c,60000);
	for(unsigned i=0;i<3;i++){
		sys_value*cb=c_callback_new(c,callback,NULL,release),*out=NULL;
		sys_value*args[]={delay,cb};
		assert(cb&&!c_call(c,"timer",2,args,&out)&&!c_drop(c,out)&&!c_drop(c,cb));
	}
	script_shutdown(&s);c_destroy(&s);
	assert(!s.objects&&!live);
}

int script_ownership_main(int argc,char**argv){
	(void)argc;(void)argv;
	for(unsigned op=0;op<20;op++)for(unsigned n=1;n<128;n++){
		if(!exercise(op,n))break;
		assert(n<127);
	}
	lifetime();
	discarded();
	puts("script ownership: failure paths and lifetime checks passed");
	return 0;
}
