/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus.h>
#include"../busctl/busctl.h"

static int bus;
static bool json;
static uint64_t last_sequence;

static const char*string(ipcbus_view v,const char*key){
	const char*s=ipcbus_view_string(ipcbus_view_get(v,key),NULL);
	return s?:"";
}

static int fail(const char*what,int r){
	fprintf(stderr,"devctl: %s: %s\n",what,strerror(r));
	return 1;
}

static int path_for(char*path,size_t size,const char*id){
	static const char hex[]="0123456789abcdef";
	if(id[0]=='/')return strlcpy(path,id,size)>=size?ENAMETOOLONG:0;
	size_t n=strlcpy(path,"/kernel/device/",size);
	for(const unsigned char*p=(const unsigned char*)id;*p;p++){
		bool plain=(*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||*p=='-';
		if(n+(plain?1:3)>=size)return ENAMETOOLONG;
		if(plain)path[n++]=*p;
		else{path[n++]='_';path[n++]=hex[*p>>4];path[n++]=hex[*p&15];}
	}
	path[n]=0;
	return *id?0:EINVAL;
}

static void print_value(ipcbus_view v){
	value_print(stdout,v,json?-1:2);
	putchar('\n');
}

static void print_row(ipcbus_view v,unsigned depth){
	for(unsigned i=0;i<depth;i++)fputs("  ",stdout);
	text_print(stdout,string(v,"Id"));
	printf("  %s  ",string(v,"Status"));
	text_print(stdout,string(v,"Driver"));
	putchar('\n');
}

static void print_tree(ipcbus_view rows,const char*parent,unsigned depth){
	if(depth>ipcbus_view_count(rows))return;
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		if(strcmp(string(row,"Parent"),parent))continue;
		print_row(row,depth);
		print_tree(rows,string(row,"Id"),depth+1);
	}
}

static int list(const char*filter,bool tree){
	ipcbus_writer w;
	ipcbus_result res={0};
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_string(&w,filter);
	int r=ipcbus_call_method_writer(bus,"/kernel/device","List",&w,&res);
	ipcbus_writer_fini(&w);
	if(r<0)return fail("List",errno);
	if(res.status<0)r=fail("List",-res.status);
	else if(json)print_value(res.value);
	else if(tree)print_tree(res.value,"",0);
	else for(size_t i=0;i<ipcbus_view_count(res.value);i++)print_row(ipcbus_view_at(res.value,i),0);
	ipcbus_result_release(bus,&res);
	return r<0?1:r;
}

static int read_properties(const char*path,ipcbus_result*res){
	int r=ipcbus_read_properties(bus,path,res)<0?errno:
		res->status<0?-res->status:res->flags&IPCBUS_MSGF_ERROR?EIO:0;
	if(r)ipcbus_result_release(bus,res);
	return r;
}

static int show(const char*id){
	char path[256];
	int r=path_for(path,sizeof(path),id);
	if(r)return fail(id,r);
	ipcbus_result res={0};
	if((r=read_properties(path,&res)))return fail(id,r);
	if(!ipcbus_view_count(res.value))r=fail(id,ENOENT);
	else print_value(res.value);
	ipcbus_result_release(bus,&res);
	return r;
}

static int why(const char*id){
	char current[128];
	char(*visited)[128]=malloc(64*128);
	if(!visited)return fail(id,ENOMEM);
	unsigned nvisited=0;
	int r=0;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	strlcpy(current,id,sizeof(current));
	while(current[0]){
		for(unsigned i=0;i<nvisited;i++)if(!strcmp(visited[i],current)){r=ELOOP;goto done;}
		if(nvisited==64){r=ELOOP;break;}
		strlcpy(visited[nvisited++],current,sizeof(visited[0]));
		char path[256];
		if((r=path_for(path,sizeof(path),current)))break;
		ipcbus_result res={0};
		if((r=read_properties(path,&res)))break;
		if(!ipcbus_view_count(res.value)){ipcbus_result_release(bus,&res);r=ENOENT;break;}
		ipcbus_view fail_reason=ipcbus_view_get(res.value,"FailReason");
		ipcbus_view defer=ipcbus_view_get(res.value,"DeferReason");
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"Id");ipcbus_write_string(&w,current);
		ipcbus_write_key(&w,"Status");ipcbus_write_string(&w,string(res.value,"StatusName"));
		ipcbus_write_key(&w,"FailReason");ipcbus_write_view(&w,fail_reason);
		ipcbus_write_key(&w,"DeferReason");ipcbus_write_view(&w,defer);
		ipcbus_write_map_end(&w);
		if(!json){
			text_print(stdout,current);
			printf(": %s",string(res.value,"StatusName"));
			int64_t error=0;
			ipcbus_view_int(ipcbus_view_get(fail_reason,"Errno"),&error);
			if(error)printf("; errno=%lld %s (%s)",(long long)error,string(fail_reason,"Message"),string(fail_reason,"Step"));
			putchar('\n');
			if(*string(defer,"Detail"))printf("  %s\n",string(defer,"Detail"));
		}
		ipcbus_view supplier=ipcbus_view_get(defer,"Supplier");
		strlcpy(current,string(supplier,"Id"),sizeof(current));
		if(!json&&!*current&&*string(supplier,"OfPath"))printf("  waiting for %s (%s)\n",string(supplier,"OfPath"),string(supplier,"Property"));
		ipcbus_result_release(bus,&res);
	}
done:
	ipcbus_write_array_end(&w);
	if(json){
		const void*data;
		size_t len;
		int encoded=ipcbus_writer_finish(&w,&data,&len);
		if(encoded)r=encoded;
		else print_value(ipcbus_view_root(data,len,NULL));
	}
	ipcbus_writer_fini(&w);
	free(visited);
	return r?fail(id,r):0;
}

static void monitor_event(int handle,int sub,const ipcbus_message*m,void*data){
	(void)handle;(void)sub;(void)data;
	if(m->type==IPCBUS_MSG_LOST){
		fprintf(stderr,"devctl: lost %llu bus events; refresh with devctl list\n",(unsigned long long)m->lost);
		if(json)printf("{\"Lost\":%llu}\n",(unsigned long long)m->lost);
		return;
	}
	if(m->type!=IPCBUS_MSG_EVENT)return;
	int64_t sequence=0;
	if(!ipcbus_view_int(ipcbus_view_get(m->value,"SEQNUM"),&sequence))return;
	if(last_sequence&&(uint64_t)sequence!=last_sequence+1){
		fprintf(stderr,"devctl: sequence gap %llu -> %llu; refresh with devctl list\n",(unsigned long long)last_sequence,(unsigned long long)sequence);
		if(json)printf("{\"GapAfter\":%llu,\"Next\":%llu}\n",(unsigned long long)last_sequence,(unsigned long long)sequence);
	}
	last_sequence=sequence;
	if(json)print_value(m->value);
	else{
		printf("%llu %s ",(unsigned long long)last_sequence,string(m->value,"ACTION"));
		text_print(stdout,string(m->value,"DEVPATH"));
		printf(" (%s)\n",string(m->value,"SUBSYSTEM"));
		ipcbus_view env=ipcbus_view_get(m->value,"ENV");
		for(size_t i=0;i<ipcbus_view_count(env);i++){
			const char*s=ipcbus_view_string(ipcbus_view_at(env,i),NULL);
			if(s){fputs("  ",stdout);text_print(stdout,s);putchar('\n');}
		}
	}
	fflush(stdout);
}

int main(int argc,char**argv){
	const char*args[3];
	unsigned n=0;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--json"))json=true;
		else if(n<3)args[n++]=argv[i];
		else goto usage;
	}
	if(!n)goto usage;
	bus=ipcbus_create();
	if(bus<0)return fail("ipcbus",errno);
	int r=0;
	if(!strcmp(args[0],"list")&&n<=2)r=list(n==2?args[1]:"all",false);
	else if(!strcmp(args[0],"tree")&&n==1)r=list("all",true);
	else if(!strcmp(args[0],"show")&&n==2)r=show(args[1]);
	else if(!strcmp(args[0],"why")&&n==2)r=why(args[1]);
	else if(!strcmp(args[0],"monitor")&&n==1){
		if(ipcbus_subscribe(bus,"/kernel/uevent","Events",monitor_event,NULL)<0)r=fail("monitor",errno);
		else while(ipcbus_poll(bus,-1)>=0||errno==EINTR);
	}else{ipcbus_destroy(bus);goto usage;}
	ipcbus_destroy(bus);
	return r;
usage:
	fputs("usage: devctl [--json] list [all|started|failed|deferred|stopped|unbound]\n"
		"       devctl [--json] show ID | why ID | tree | monitor\n",stderr);
	return 2;
}
