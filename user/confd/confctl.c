/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<conf.h>
#include<errno.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static bool json;

static void usage(FILE*out){
	fputs("Usage: confctl [--json|--yaml] COMMAND [ARGUMENT...]\n"
	      "  get PATH                 read a value or subtree\n"
	      "  set PATH JSON-VALUE      write a value\n"
	      "  unset PATH               remove a value or subtree\n"
	      "  list PATH                list a directory's children\n"
	      "  tree PATH                print a subtree\n"
	      "  watch PATH               print changes below a path\n"
	      "  export PATH [FILE]       export JSON or YAML\n"
	      "  import PATH [FILE]       import JSON or YAML\n",out);
}

static void escaped(const char*s,size_t n){
	putchar('"');
	for(size_t i=0;i<n;i++){
		unsigned char c=s[i];
		switch(c){
		case '"':fputs("\\\"",stdout);break;
		case '\\':fputs("\\\\",stdout);break;
		case '\n':fputs("\\n",stdout);break;
		case '\r':fputs("\\r",stdout);break;
		case '\t':fputs("\\t",stdout);break;
		default:
			if(c<0x20)fprintf(stdout,"\\u%04x",c);
			else putchar(c);
		}
	}
	putchar('"');
}

static int json_value(const ipcbus_value*v){
	size_t n;
	const char*s;
	switch(ipcbus_value_type(v)){
	case IPCBUS_TYPE_NULL:return fputs("null",stdout)<0;
	case IPCBUS_TYPE_BOOL:{bool b;return !ipcbus_value_as_bool(v,&b)||fputs(b?"true":"false",stdout)<0;}
	case IPCBUS_TYPE_INTEGER:{int64_t i;return !ipcbus_value_as_int(v,&i)||fprintf(stdout,"%lld",(long long)i)<0;}
	case IPCBUS_TYPE_NUMBER:{double d;return !ipcbus_value_as_number(v,&d)||fprintf(stdout,"%.17g",d)<0;}
	case IPCBUS_TYPE_STRING:
		s=ipcbus_value_as_string(v,&n);
		if(!s)return -1;
		escaped(s,n);return 0;
	case IPCBUS_TYPE_ARRAY:
		putchar('[');
		for(size_t i=0;i<ipcbus_value_count(v);i++){
			if(i)putchar(',');
			if(json_value(ipcbus_value_at(v,i))<0)return -1;
		}
		return fputs("]",stdout)<0;
	case IPCBUS_TYPE_MAP:
		putchar('{');
		for(size_t i=0;i<ipcbus_value_count(v);i++){
			const char*key=ipcbus_value_key_at(v,i);
			if(!key)return -1;
			if(i)putchar(',');
			escaped(key,strlen(key));putchar(':');
			if(json_value(ipcbus_value_at(v,i))<0)return -1;
		}
		return fputs("}",stdout)<0;
	default:
		return fputs("null",stdout)<0;
	}
}

static int read_input(const char*path,char**text){
	FILE*f=stdin;
	size_t capacity=4096,length=0,n;
	char*data;
	if(path&&strcmp(path,"-")){
		if(!(f=fopen(path,"r")))return -1;
	}
	if(!(data=malloc(capacity+1))){if(f!=stdin)fclose(f);return -1;}
	while((n=fread(data+length,1,capacity-length,f))>0){
		length+=n;
		if(length==capacity){
			char*next;
			if(capacity>=16U*1024U*1024U){errno=EFBIG;break;}
			capacity*=2;
			if(!(next=realloc(data,capacity+1)))break;
			data=next;
		}
	}
	if(ferror(f)){if(f!=stdin)fclose(f);free(data);return -1;}
	if(f!=stdin)fclose(f);
	data[length]=0;*text=data;return 0;
}

static int print_value(int bus,const char*path,bool list){
	ipcbus_value*v=NULL;
	if(list?conf_list(bus,path,&v)<0:conf_get(bus,path,&v)<0)return -1;
	if(json){
		int r=json_value(v);
		putchar('\n');ipcbus_value_free(v);return r;
	}
	if(list){
		for(size_t i=0;i<ipcbus_value_count(v);i++){
			const char*key=ipcbus_value_key_at(v,i);
			if(key)puts(key);
		}
		ipcbus_value_free(v);return 0;
	}
	{
		ipcbus_value*text=NULL;
		int r=conf_export(bus,path,"yaml",&text);
		if(!r){
			const char*s=ipcbus_value_as_string(text,NULL);
			if(s)fputs(s,stdout);
		}
		ipcbus_value_free(text);ipcbus_value_free(v);return r;
	}
}

static int parse_value(int bus,const char*path,const char*text){
	if(conf_import(bus,path,"json",text)==0)return 0;
	size_t length=strlen(text),capacity=length*6+3,used=1;
	char*quoted=malloc(capacity);
	if(!quoted)return -1;
	quoted[0]='"';
	for(size_t i=0;i<length;i++){
		unsigned char c=text[i];
		if(c=='"'||c=='\\')quoted[used++]='\\',quoted[used++]=c;
		else if(c=='\n')quoted[used++]='\\',quoted[used++]='n';
		else if(c=='\r')quoted[used++]='\\',quoted[used++]='r';
		else if(c=='\t')quoted[used++]='\\',quoted[used++]='t';
		else if(c<0x20)used+=(size_t)snprintf(quoted+used,capacity-used,"\\u%04x",c);
		else quoted[used++]=c;
	}
	quoted[used++]='"';quoted[used]=0;
	int r=conf_import(bus,path,"json",quoted);
	free(quoted);return r;
}

static volatile sig_atomic_t stopping;
static void stop(int signal){(void)signal;stopping=1;}
static void changed(int bus,int subscription,const ipcbus_message*message,void*data){
	(void)bus;(void)subscription;
	const char*prefix=data;
	const char*path=ipcbus_view_string(ipcbus_view_get(message->value,"path"),NULL);
	if(conf_changed(message,prefix)){
		printf("%s\n",path?path:"/");
		fflush(stdout);
	}
}

int confctl_main(int argc,char**argv){
	int bus=-1,status=1,first=1;
	const char*command,*path;
	signal(SIGTERM,stop);signal(SIGINT,stop);
	while(first<argc&&!strncmp(argv[first],"--",2)){
		if(!strcmp(argv[first],"--json"))json=true;
		else if(!strcmp(argv[first],"--yaml"))json=false;
		else break;
		first++;
	}
	if(first>=argc||!strcmp(argv[first],"--help")||!strcmp(argv[first],"-h")){
		usage(first<argc?stdout:stderr);return first<argc?0:2;
	}
	command=argv[first++];
	if(first>=argc){usage(stderr);return 2;}
	path=argv[first++];
	if((bus=ipcbus_create())<0){perror("confctl");return 1;}
	if(!strcmp(command,"get")||!strcmp(command,"tree")){
		if(first!=argc)goto invalid;
		status=print_value(bus,path,false)<0?1:0;
	}else if(!strcmp(command,"list")){
		if(first!=argc)goto invalid;
		status=print_value(bus,path,true)<0?1:0;
	}else if(!strcmp(command,"set")){
		if(first+1!=argc)goto invalid;
		status=parse_value(bus,path,argv[first])<0?1:0;
	}else if(!strcmp(command,"unset")){
		if(first!=argc)goto invalid;
		status=conf_delete(bus,path)<0?1:0;
	}else if(!strcmp(command,"watch")){
		int subscription;
		if(first!=argc)goto invalid;
		if((subscription=conf_watch(bus,changed,(void*)path))<0){
			perror("confctl: watch");goto done;
		}
		while(!stopping){
			struct pollfd pfd={.fd=bus,.events=POLLIN};
			if(poll(&pfd,1,1000)<0&&errno!=EINTR)break;
			if(ipcbus_poll(bus,0)<0&&errno!=EINTR)break;
		}
		ipcbus_close(subscription);status=0;
	}else if(!strcmp(command,"export")||!strcmp(command,"import")){
		const char*file=first<argc?argv[first++]:NULL;
		if(first!=argc)goto invalid;
		if(!strcmp(command,"export")){
			ipcbus_value*text=NULL;
			const char*s;
			FILE*out;
			if(conf_export(bus,path,json?"json":"yaml",&text)<0)goto done;
			s=ipcbus_value_as_string(text,NULL);
			out=file&&strcmp(file,"-")?fopen(file,"w"):stdout;
			if(!out||!s||fputs(s,out)<0){
				if(out&&out!=stdout)fclose(out);
				ipcbus_value_free(text);goto done;
			}
			if(out!=stdout)fclose(out);
			ipcbus_value_free(text);status=0;
		}else{
			char*text=NULL;
			if(read_input(file,&text)<0)goto done;
			status=conf_import(bus,path,json?"json":"yaml",text)<0?1:0;
			free(text);
		}
	}else{
invalid:
		usage(stderr);status=2;
	}
done:
	if(status)perror("confctl");
	ipcbus_destroy(bus);
	return status;
}
