/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<script-sys.h>
#include<assert.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<stdarg.h>

static sys_value*sub,*watch;
static unsigned events;

static sys_value*invoke(sys_context*c,const char*name,size_t n,sys_value**args){
	sys_value*out=NULL;
	assert(sys.call(c,name,n,args,&out)==0&&out);
	return out;
}
#define CALL(c,name,...) invoke(c,name,sizeof((sys_value*[]){NULL,##__VA_ARGS__})/sizeof(sys_value*)-1,((sys_value*[]){NULL,##__VA_ARGS__})+1)
#define S(c,s) sys.string(c,s,sizeof(s)-1)
#define I(c,n) sys.integer(c,n)

static int64_t integer(sys_context*c,sys_value*v){
	int64_t n=0;assert(sys.as_integer(c,v,&n)==0);return n;
}
static bool text(sys_context*c,sys_value*v,const char*s,size_t len){
	const void*p;size_t n;
	return sys.bytes(c,v,&p,&n)==0&&n==len&&!memcmp(p,s,n);
}
static void closed(sys_context*c,sys_value*v){ sys.drop(c,CALL(c,"close",v)); }

static double sum(int n,...){
	va_list args;double result=0;
	va_start(args,n);
	for(int i=0;i<n;i++)result+=va_arg(args,double);
	va_end(args);return result;
}

static int callback(sys_context*c,sys_value*e,void*data){
	long id=(long)data;
	if(id==1&&integer(c,sys.get(c,e,"type"))==1){
		assert(text(c,sys.get(c,e,"value"),"event",5));events|=1;closed(c,sub);
	}else if(id==2&&integer(c,sys.get(c,e,"type"))==7){
		assert(integer(c,sys.get(c,e,"value"))==17);events|=2;closed(c,watch);
	}else if(id==3){
		assert(integer(c,sys.get(c,e,"error"))==0&&integer(c,sys.get(c,e,"status"))==0);
		sys_value*v=sys.get(c,e,"value"),*memory=sys.get(c,v,"memory");
		assert(integer(c,sys.get(c,v,"number"))==23);
		assert(text(c,CALL(c,"shm.read",memory),"a\0b",3));closed(c,memory);events|=4;
	}else if(id==4)events|=8;
	else if(id==5)events|=16;
	else if(id==6){
		assert(events==31);
		CALL(c,"print",S(c,"script common: values errors buffers files processes confd log bus async timers OK"));
	}else if(!id)assert(0);
	return 0;
}

int script_main(sys_context*c){
	assert(sys.version==SYS_ABI_VERSION&&sys.size==sizeof(sys));
	assert(sum(3,1.5,2.5,3.0)==7.0);
	char formatted[64];
	assert(snprintf(formatted,sizeof(formatted),"%lld %.2f",9223372036854775807LL,1.25)>0);
	assert(!strcmp(formatted,"9223372036854775807 1.25"));
	assert(integer(c,CALL(c,"echo",I(c,9223372036854775807LL)))==9223372036854775807LL);
	double negative=0;
	assert(sys.as_number(c,CALL(c,"echo",sys.number(c,-0.0)),&negative)==0&&1.0/negative<0);
	volatile long double a=0x1p100L,b=2.0L;
	assert((a*b)/a==2.0L);
	volatile long double tiny=0x1p-16000L;
	assert(tiny*0x1p16000L==1.0L);
	sys_value*tree=sys.map(c),*items=sys.array(c);
	assert(sys.append(c,items,sys.boolean(c,true))==0&&sys.append(c,items,sys.null(c))==0);
	assert(sys.append(c,items,I(c,-42))==0&&sys.append(c,items,sys.number(c,1.25))==0);
	assert(sys.append(c,items,S(c,"hello"))==0&&sys.set(c,tree,"items",items)==0);
	sys_value*echo=CALL(c,"echo",tree),*got=sys.get(c,echo,"items");
	assert(sys.count(c,got)==5&&sys.type(c,sys.at(c,got,1))==SYS_NULL);
	assert(integer(c,sys.at(c,got,2))==-42&&text(c,sys.at(c,got,4),"hello",5));
	assert(!strcmp(sys.key(c,tree,0),"items"));
	assert(sys.set(c,tree,"items",I(c,4))==0&&sys.count(c,got)==5);
	assert(sys.retain(c,got)==0&&sys.drop(c,got)==0);
	sys_value*out=got;
	assert(sys.call(c,"missing",0,NULL,&out)==-ENOSYS&&!out);
	sys_value*bad[]={S(c,"bad\0path"),S(c,"w")};
	assert(sys.call(c,"file.open",2,bad,&out)==-EINVAL&&!out);
	assert(!sys.string(c,"\xff",1)&&errno==EILSEQ);
	sys_value*deep=sys.null(c);
	for(int i=0;i<32;i++){
		sys_value*outer=sys.array(c);assert(sys.append(c,outer,deep)==0);deep=outer;
	}
	assert(sys.append(c,sys.array(c),deep)==-EOVERFLOW);
	sys_value*bytes=CALL(c,"buffer",S(c,"a\0b"));
	assert(text(c,CALL(c,"text",bytes),"a\0b",3));
	sys_value*file=CALL(c,"file.open",S(c,"/tmp/script-data"),S(c,"w"));
	assert(integer(c,CALL(c,"file.write",file,bytes))==3);closed(c,file);closed(c,file);
	file=CALL(c,"file.open",S(c,"/tmp/script-data"),S(c,"r"));
	assert(text(c,CALL(c,"file.read",file,I(c,8)),"a\0b",3));closed(c,file);
	sys_value*partmgr=CALL(c,"partmgr.open",S(c,"/tmp/script-data"));
	sys_value*partmgr_args[]={partmgr};out=NULL;
	assert(sys.call(c,"partmgr.gpt.load",1,partmgr_args,&out)<0&&!out);
	out=NULL;assert(sys.call(c,"partmgr.open",1,(sys_value*[]){S(c,"/tmp/script-data")},&out)<0&&!out);
	closed(c,partmgr);
	sys_value*argv=sys.array(c);
	sys.append(c,argv,S(c,"/bin/sh"));sys.append(c,argv,S(c,"-c"));sys.append(c,argv,S(c,"exit 7"));
	assert(integer(c,CALL(c,"process.wait",CALL(c,"process.spawn",argv)))==7);
	CALL(c,"conf.set",S(c,"/script-test/value"),echo);
	assert(integer(c,sys.at(c,sys.get(c,CALL(c,"conf.get",S(c,"/script-test/value")),"items"),2))==-42);
	CALL(c,"conf.delete",S(c,"/script-test/value"));
	CALL(c,"log",I(c,6),S(c,"script-test"),S(c,"shared backend"));
	assert(integer(c,sys.at(c,sys.get(c,CALL(c,"bus.call",S(c,"/script-test"),S(c,"Echo"),echo),"items"),2))==-42);
	file=CALL(c,"file.open",S(c,"/tmp/script-data"),S(c,"r"));
	sys_value*payload=sys.map(c);sys.set(c,payload,"file",file);
	sys_value*received=sys.get(c,CALL(c,"bus.call",S(c,"/script-test"),S(c,"Echo"),payload),"file");
	closed(c,file);assert(sys.type(c,received)==SYS_RESOURCE);
	assert(text(c,CALL(c,"file.read",received,I(c,8)),"a\0b",3));closed(c,received);
	sys_value*memory=CALL(c,"shm.create",I(c,3));
	assert(integer(c,CALL(c,"shm.write",memory,bytes))==3);
	sys_value*shared=CALL(c,"bus.call",S(c,"/script-test"),S(c,"Echo"),memory);
	assert(text(c,CALL(c,"shm.read",shared),"a\0b",3));closed(c,shared);
	CALL(c,"bus.set",S(c,"/script-test"),S(c,"Value"),I(c,17));
	assert(integer(c,CALL(c,"bus.get",S(c,"/script-test"),S(c,"Value")))==17);
	sub=CALL(c,"bus.subscribe",S(c,"/script-test"),S(c,"Changed"),sys.callback(c,callback,(void*)1,NULL));
	watch=CALL(c,"bus.watch",S(c,"/script-test"),S(c,"Value"),sys.callback(c,callback,(void*)2,NULL));
	payload=sys.map(c);sys.set(c,payload,"number",I(c,23));sys.set(c,payload,"memory",memory);
	CALL(c,"bus.call_async",S(c,"/script-test"),S(c,"Echo"),payload,sys.callback(c,callback,(void*)3,NULL));
	closed(c,memory);CALL(c,"bus.call",S(c,"/script-test"),S(c,"Emit"),sys.null(c));
	closed(c,CALL(c,"timer",I(c,0),sys.callback(c,callback,NULL,NULL)));
	CALL(c,"timer",I(c,0),sys.callback(c,callback,(void*)4,NULL));
	sys_value*cb=sys.callback(c,callback,(void*)5,NULL);
	sys.drop(c,CALL(c,"timer",I(c,0),cb));sys.drop(c,cb);
	CALL(c,"timer",I(c,100),sys.callback(c,callback,(void*)6,NULL));
	return 0;
}
