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
static const char*namespace_name;

static void usage(FILE*out){
	fputs("Usage: confctl [--json|--yaml] [--ns NAME] COMMAND [ARGUMENT...]\n"
	      "  get PATH                 read a value or subtree\n"
	      "  set PATH JSON-VALUE      write a value\n"
	      "  unset PATH               remove a value or subtree\n"
	      "  list PATH                list a directory's children\n"
	      "  tree PATH                print a subtree\n"
	      "  watch PATH               print changes below a path\n"
	      "  export PATH [FILE]       export JSON or YAML\n"
	      "  import PATH [FILE]       import JSON or YAML\n"
	      "  ns list                  list accessible namespaces\n"
	      "  ns create NAME [OPTIONS] create a namespace\n"
	      "  ns delete NAME           delete a namespace\n"
	      "  ns info NAME             show namespace metadata\n"
	      "  ns readonly NAME on|off  change namespace write protection\n"
	      "create options: --owner UID --group GID --mode OCTAL --quota BYTES\n"
	      "                --parent NAME (repeatable) --readonly\n",out);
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
			const ipcbus_value*item;
			if(!key||!(item=ipcbus_value_get(v,key)))return -1;
			if(i)putchar(',');
			escaped(key,strlen(key));putchar(':');
			if(json_value(item)<0)return -1;
		}
		return fputs("}",stdout)<0;
	default:
		return fputs("null",stdout)<0;
	}
}

static int print_info(const ipcbus_value*info){
	const char*name=ipcbus_value_as_string(ipcbus_value_get(info,"name"),NULL);
	int64_t owner,group,mode,quota;
	bool readonly,builtin;
	const ipcbus_value*parents=ipcbus_value_get(info,"parents");
	if(json){
		if(json_value(info)<0)return -1;
		putchar('\n');return 0;
	}
	if(!name||!ipcbus_value_as_int(ipcbus_value_get(info,"owner"),&owner)||
	   !ipcbus_value_as_int(ipcbus_value_get(info,"group"),&group)||
	   !ipcbus_value_as_int(ipcbus_value_get(info,"mode"),&mode)||
	   !ipcbus_value_as_int(ipcbus_value_get(info,"quota"),&quota)||
	   !ipcbus_value_as_bool(ipcbus_value_get(info,"readonly"),&readonly)||
	   !ipcbus_value_as_bool(ipcbus_value_get(info,"system"),&builtin))return -1;
	printf("name: %s\nowner: %lld\ngroup: %lld\nmode: %03llo\nquota: %lld\n"
		"readonly: %s\nsystem: %s\nparents: [",name,(long long)owner,
		(long long)group,(unsigned long long)mode,(long long)quota,
		readonly?"true":"false",builtin?"true":"false");
	for(size_t i=0;i<ipcbus_value_count(parents);i++){
		const char*parent=ipcbus_value_as_string(ipcbus_value_at(parents,i),NULL);
		if(!parent)return -1;
		printf("%s%s",i?", ":"",parent);
	}
	return fputs("]\n",stdout)<0;
}

static int ns_list(int bus){
	ipcbus_value*list=NULL;
	if(conf_namespace_list(bus,&list)<0)return -1;
	if(json){
		int r=json_value(list);
		putchar('\n');ipcbus_value_free(list);return r;
	}
	for(size_t i=0;i<ipcbus_value_count(list);i++){
		const char*name=ipcbus_value_as_string(
			ipcbus_value_get(ipcbus_value_at(list,i),"name"),NULL);
		if(name)puts(name);
	}
	ipcbus_value_free(list);return 0;
}

static int ns_info(int bus,const char*name){
	ipcbus_value*info=NULL;
	if(conf_namespace_info(bus,name,&info)<0)return -1;
	int r=print_info(info);
	ipcbus_value_free(info);return r;
}

static int ns_create(int bus,int argc,char**argv){
	const char*parents[CONF_NAMESPACE_PARENTS_MAX];
	const char*name;
	size_t parent_count=0;
	unsigned long owner=(unsigned long)getuid(),group=(unsigned long)getgid();
	unsigned long mode=0700,quota=CONF_NAMESPACE_DEFAULT_QUOTA;
	bool readonly=false;
	char*end;
	if(argc<1){usage(stderr);return 2;}
	name=argv[0];
	for(int i=1;i<argc;i++){
		const char*value=NULL;
		if(!strcmp(argv[i],"--readonly")){readonly=true;continue;}
		if(i+1>=argc){usage(stderr);return 2;}
		value=argv[++i];
		errno=0;
		if(!strcmp(argv[i-1],"--owner"))owner=strtoul(value,&end,10);
		else if(!strcmp(argv[i-1],"--group"))group=strtoul(value,&end,10);
		else if(!strcmp(argv[i-1],"--mode"))mode=strtoul(value,&end,8);
		else if(!strcmp(argv[i-1],"--quota"))quota=strtoul(value,&end,10);
		else if(!strcmp(argv[i-1],"--parent")){
			if(parent_count==CONF_NAMESPACE_PARENTS_MAX){usage(stderr);return 2;}
			parents[parent_count++]=value;continue;
		}else{usage(stderr);return 2;}
		if(errno||end==value||*end){usage(stderr);return 2;}
	}
	if(owner>UINT32_MAX||group>UINT32_MAX||mode>0777||
	   quota<CONF_NAMESPACE_MIN_QUOTA||quota>CONF_NAMESPACE_MAX_QUOTA){
		errno=EINVAL;return -1;
	}
	return conf_namespace_create(bus,name,(uid_t)owner,(gid_t)group,(mode_t)mode,
		(size_t)quota,parents,parent_count,readonly);
}

static int ns_command(int bus,int argc,char**argv){
	if(argc<1){usage(stderr);return 2;}
	if(!strcmp(argv[0],"list")){
		if(argc!=1){usage(stderr);return 2;}
		return ns_list(bus)<0?1:0;
	}
	if(!strcmp(argv[0],"info")){
		if(argc!=2){usage(stderr);return 2;}
		return ns_info(bus,argv[1])<0?1:0;
	}
	if(!strcmp(argv[0],"create")){
		int r=ns_create(bus,argc-1,argv+1);
		if(r>=0&&conf_namespace_flush(bus)<0)r=-1;
		return r<0?1:0;
	}
	if(!strcmp(argv[0],"delete")||!strcmp(argv[0],"remove")){
		if(argc!=2){usage(stderr);return 2;}
		return conf_namespace_delete(bus,argv[1])<0?1:0;
	}
	if(!strcmp(argv[0],"readonly")){
		bool readonly;
		if(argc!=3){usage(stderr);return 2;}
		if(!strcmp(argv[2],"on"))readonly=true;
		else if(!strcmp(argv[2],"off"))readonly=false;
		else{usage(stderr);return 2;}
		return conf_namespace_set_readonly(bus,argv[1],readonly)<0?1:0;
	}
	usage(stderr);return 2;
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
	if(list?conf_list_ns(bus,namespace_name,path,&v)<0:
		conf_get_ns(bus,namespace_name,path,&v)<0)return -1;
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
		int r=conf_export_ns(bus,namespace_name,path,"yaml",&text);
		if(!r){
			const char*s=ipcbus_value_as_string(text,NULL);
			if(s)fputs(s,stdout);
		}
		ipcbus_value_free(text);ipcbus_value_free(v);return r;
	}
}

static int parse_value(int bus,const char*path,const char*text){
	if(conf_import_ns(bus,namespace_name,path,"json",text)==0)return 0;
	if(errno!=EINVAL)return -1;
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
	int r=conf_import_ns(bus,namespace_name,path,"json",quoted);
	free(quoted);return r;
}

static volatile sig_atomic_t stopping;
static void stop(int signal){(void)signal;stopping=1;}
static void changed(int bus,int subscription,const ipcbus_message*message,void*data){
	(void)bus;(void)subscription;
	const char*prefix=data;
	const char*path=ipcbus_view_string(ipcbus_view_get(message->value,"path"),NULL);
	bool match=namespace_name?conf_changed_ns(message,namespace_name,prefix):
		conf_changed(message,prefix);
	if(match){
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
		else if(!strcmp(argv[first],"--ns")&&first+1<argc)namespace_name=argv[++first];
		else if(!strncmp(argv[first],"--ns=",5))namespace_name=argv[first]+5;
		else break;
		first++;
	}
	if(first>=argc||!strcmp(argv[first],"--help")||!strcmp(argv[first],"-h")){
		usage(first<argc?stdout:stderr);return first<argc?0:2;
	}
	command=argv[first++];
	if((bus=ipcbus_create())<0){perror("confctl");return 1;}
	if(!strcmp(command,"ns")){
		status=ns_command(bus,argc-first,argv+first);
		goto done;
	}
	if(first>=argc){usage(stderr);status=2;goto done;}
	path=argv[first++];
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
		status=conf_delete_ns(bus,namespace_name,path)<0?1:0;
	}else if(!strcmp(command,"watch")){
		int subscription;
		if(first!=argc)goto invalid;
		if(namespace_name)subscription=conf_watch_ns(bus,namespace_name,changed,(void*)path);
		else{
			ipcbus_value*info=NULL;
			const char*current;
			int saved;
			if(conf_namespace_current(bus,&info)<0)goto done;
			current=ipcbus_value_as_string(ipcbus_value_get(info,"name"),NULL);
			subscription=current?conf_watch_ns(bus,current,changed,(void*)path):-1;
			if(!current)errno=EINVAL;
			saved=errno;ipcbus_value_free(info);errno=saved;
		}
		if(subscription<0){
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
			if(conf_export_ns(bus,namespace_name,path,json?"json":"yaml",&text)<0)goto done;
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
			status=conf_import_ns(bus,namespace_name,path,json?"json":"yaml",text)<0?1:0;
			free(text);
		}
	}else{
invalid:
		usage(stderr);status=2;
	}
done:
	if(status)perror("confctl");
	if(bus>=0)ipcbus_destroy(bus);
	fflush(stdout);
	return status;
}

#ifdef CONFCTL_STANDALONE
int main(int argc,char**argv){
	return confctl_main(argc,argv);
}
#endif
