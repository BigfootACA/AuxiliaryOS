/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netctl.h"

#define NETD_ROOT "/system/network"

typedef struct line{char*text;unsigned indent;}line;

static volatile sig_atomic_t monitoring;

static void stop_monitor(int number){(void)number;monitoring=0;}

int netctl_snapshot(int bus,cJSON**out){
	return net_tool_snapshot(bus,out);
}

static int root_state(int bus,cJSON**out){
	ipcbus_result result={0};int r=0;
	if(ipcbus_read_property(bus,NETD_ROOT,"State",&result)<0)return errno;
	if(result.status<0)r=-result.status;
	else if(net_bus_to_json(result.value,out))r=ENOMEM;
	ipcbus_result_release(bus,&result);return r;
}

static int call_result(int bus,const char*path,const char*name,
	const cJSON*arguments,cJSON**result){
	ipcbus_value*value=NULL;ipcbus_result answer={0};int r;
	if(arguments&&(r=net_json_to_bus(arguments,&value)))return r;
	if(ipcbus_call_method(bus,path,name,value,&answer)<0)r=errno;
	else if(answer.status<0)r=-answer.status;
	else if(result&&net_bus_to_json(answer.value,result))r=ENOMEM;
	else r=0;
	ipcbus_value_free(value);ipcbus_result_release(bus,&answer);return r;
}

static cJSON*find_object(cJSON*root,const char*collection,const char*name,
	const char*id_key,const char*name_key){
	cJSON*array=cJSON_GetObjectItemCaseSensitive(root,collection);
	cJSON*found=NULL;
	if(!cJSON_IsArray(array))return NULL;
	for(cJSON*item=array->child;item;item=item->next){
		if(!strcmp(net_json_string(item,id_key,""),name))return item;
		if(!strcmp(net_json_string(item,name_key,""),name)){
			if(found)return (cJSON*)(uintptr_t)EEXIST;
			found=item;
		}
	}
	return found;
}

static int object_id(int bus,const char*name,const char*collection,
	const char*id_key,const char*name_key,char*out,size_t size){
	cJSON*root=NULL,*object;int r;
	if((r=netctl_snapshot(bus,&root)))return r;
	object=find_object(root,collection,name,id_key,name_key);
	if(object==(cJSON*)(uintptr_t)EEXIST)r=EEXIST;
	else if(!object)r=ENOENT;
	else{strlcpy(out,net_json_string(object,id_key,""),size);r=0;}
	cJSON_Delete(root);return r;
}

static int profile_id(int bus,const char*name,char*out,size_t size){
	return object_id(bus,name,"profiles","id","name",out,size);
}

static int link_id(int bus,const char*name,char*out,size_t size){
	return object_id(bus,name,"links","id","name",out,size);
}

static int operation_call(int bus,const netctl_options*options,
	const char*path,const char*name,const cJSON*arguments){
	cJSON*answer=NULL;int r;
	if((r=call_result(bus,path,name,arguments,&answer)))return r;
	{
		const char*operation=net_json_string(answer,"operation",NULL);
		if(options->wait&&operation&&!strncmp(operation,NETD_ROOT"/",
			strlen(NETD_ROOT"/"))){
			r=netctl_wait(bus,options,operation);
			cJSON_Delete(answer);
			return r;
		}
	}
	netctl_output(options,answer);cJSON_Delete(answer);return 0;
}

static int load_file(const char*path,char**text,size_t*length){
	char*buffer;size_t used=0,capacity=256U*1024U;int fd=STDIN_FILENO;
	if(!(buffer=malloc(capacity+1)))return ENOMEM;
	if(strcmp(path,"-")){
		struct stat st;
		if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0){int r=errno;free(buffer);return r;}
		if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<0||
		   (size_t)st.st_size>capacity){
			int r=errno;close(fd);free(buffer);return r?:E2BIG;
		}
	}
	while(used<capacity){
		ssize_t got=read(fd,buffer+used,capacity-used);
		if(got<0){
			if(errno==EINTR)continue;
			int r=errno;
			if(fd!=STDIN_FILENO)close(fd);
			free(buffer);
			return r;
		}
		if(!got)break;
		used+=(size_t)got;
	}
	if(fd!=STDIN_FILENO)close(fd);
	buffer[used]=0;
	*text=buffer;*length=used;return 0;
}

static int load_json(const char*path,cJSON**out){
	char*text=NULL;size_t length;int r;
	if((r=load_file(path,&text,&length)))return r;
	if(!(*out=net_json_load(text,length)))r=EINVAL;
	free(text);return r;
}

static char*trim(char*text){
	while(*text==' '||*text=='\t')text++;
	char*end=text+strlen(text);
	while(end>text&&(end[-1]==' '||end[-1]=='\t'))*--end=0;
	return text;
}

static cJSON*scalar(const char*text){
	char copy[1024];size_t length=strlen(text);
	if(length>=sizeof(copy))return NULL;
	if(length>=2&&((text[0]=='"'&&text[length-1]=='"')||
	   (text[0]=='\''&&text[length-1]=='\''))){
		memcpy(copy,text+1,length-2);copy[length-2]=0;
		return cJSON_CreateString(copy);
	}
	if(!strcmp(text,"true"))return cJSON_CreateBool(true);
	if(!strcmp(text,"false"))return cJSON_CreateBool(false);
	if(!strcmp(text,"null")||!strcmp(text,"~"))return cJSON_CreateNull();
	{
		char*end;long value=strtol(text,&end,10);
		if(*text&&!*end&&value>=INT_MIN&&value<=INT_MAX)
			return cJSON_CreateNumber((double)value);
	}
	strlcpy(copy,text,sizeof(copy));
	return cJSON_CreateString(copy);
}

static cJSON*parse_block(line*lines,size_t count,size_t*at,unsigned indent){
	cJSON*result;
	bool sequence;
	if(*at>=count||lines[*at].indent<indent)return cJSON_CreateNull();
	sequence=lines[*at].indent==indent&&!strncmp(lines[*at].text,"- ",2);
	result=sequence?cJSON_CreateArray():cJSON_CreateObject();
	if(!result)return NULL;
	while(*at<count&&lines[*at].indent==indent){
		char*text=lines[*at].text;
		if(sequence){
			char*item,*colon;
			if(strncmp(text,"- ",2))break;
			item=trim(text+2);(*at)++;
			if(!*item){
				cJSON_AddItemToArray(result,parse_block(lines,count,at,indent+2));
				continue;
			}
			colon=strchr(item,':');
			if(colon){
				cJSON*object=cJSON_CreateObject();
				char key[256];size_t key_length=(size_t)(colon-item);
				if(key_length>=sizeof(key)){cJSON_Delete(object);break;}
				memcpy(key,item,key_length);key[key_length]=0;
				cJSON_AddItemToObject(object,trim(key),scalar(trim(colon+1)));
				while(*at<count&&lines[*at].indent==indent+2){
					char*next=lines[*at].text,*next_colon=strchr(next,':');
					size_t next_length;
					if(!next_colon)break;
					next_length=(size_t)(next_colon-next);
					if(next_length>=sizeof(key))break;
					memcpy(key,next,next_length);key[next_length]=0;
					cJSON_AddItemToObject(object,trim(key),
						scalar(trim(next_colon+1)));
					(*at)++;
				}
				cJSON_AddItemToArray(result,object);
			}else cJSON_AddItemToArray(result,scalar(item));
		}else{
			char*colon=strchr(text,':'),key[256];
			size_t key_length;
			if(!colon)break;
			key_length=(size_t)(colon-text);
			if(key_length>=sizeof(key))break;
			memcpy(key,text,key_length);key[key_length]=0;(*at)++;
			if(!*trim(colon+1)&&*at<count&&lines[*at].indent>indent)
				cJSON_AddItemToObject(result,trim(key),parse_block(lines,count,at,
					lines[*at].indent));
			else cJSON_AddItemToObject(result,trim(key),scalar(trim(colon+1)));
		}
	}
	return result;
}

static cJSON*parse_yaml(char*text,size_t length){
	line*lines=malloc(1024*sizeof(*lines));size_t count=0,at=0;char*line_start=text;
	cJSON*result;
	if(!lines)return NULL;
	for(size_t i=0;i<=length&&count<1024;i++){
		char*save=NULL,*comment,*content;
		unsigned indent=0;
		if(i!=length&&text[i]!='\n')continue;
		if(i!=length){text[i]=0;save=&text[i+1];}
		comment=strchr(line_start,'#');if(comment)*comment=0;
		content=line_start;
		while(*content==' ')indent++,content++;
		content=trim(content);
		if(*content&&strcmp(content,"---")&&strcmp(content,"...")){
			lines[count].text=content;lines[count].indent=indent;count++;
		}
		if(!save)break;
		line_start=save;
	}
	result=parse_block(lines,count,&at,0);
	free(lines);
	return result;
}

static int import_unit(int bus,const netctl_options*options,const char*file){
	char*text=NULL;size_t length;cJSON*doc=NULL,*network,*profile=NULL;
	cJSON*answer=NULL,*state=NULL,*args=NULL;int r;
	if((r=load_file(file,&text,&length)))return r;
	if(!(doc=parse_yaml(text,length))){free(text);return EINVAL;}
	free(text);
	network=cJSON_GetObjectItemCaseSensitive(doc,"network");
	if(!network)network=doc;
	if(!cJSON_IsObject(network)){r=EINVAL;goto done;}
	profile=cJSON_CreateObject();args=cJSON_CreateObject();
	if(!profile||!args){r=ENOMEM;goto done;}
	cJSON_AddStringToObject(profile,"name",net_json_string(doc,"name",
		"imported"));
	cJSON_AddStringToObject(profile,"type","wired");
	cJSON_AddBoolToObject(profile,"autoconnect",true);
	cJSON_AddNumberToObject(profile,"priority",0);
	cJSON_AddItemToObject(profile,"network",cJSON_Duplicate(network,1));
	if((r=root_state(bus,&state)))goto done;
	cJSON_AddItemToObject(args,"profile",profile);profile=NULL;
	cJSON_AddNumberToObject(args,"expected_revision",
		(double)net_json_int(state,"config_revision",1,1,INT_MAX));
	r=call_result(bus,NETD_ROOT,"AddProfile",args,&answer);
	if(!r)netctl_output(options,answer);
done:cJSON_Delete(state);cJSON_Delete(args);cJSON_Delete(profile);
	cJSON_Delete(answer);cJSON_Delete(doc);return r;
}

static int command_status(int bus,const netctl_options*options){
	cJSON*state=NULL;int r=root_state(bus,&state);
	if(r)return r;
	netctl_output(options,state);cJSON_Delete(state);return 0;
}

static int command_link(int bus,const netctl_options*options,int argc,
	char**argv){
	cJSON*root=NULL,*value=NULL,*args=NULL;char id[NETD_ID_MAX];int r;
	if(!argc)return EINVAL;
	if(!strcmp(argv[0],"list")){
		if((r=netctl_snapshot(bus,&root)))return r;
		netctl_output(options,cJSON_GetObjectItemCaseSensitive(root,"links"));
		cJSON_Delete(root);return 0;
	}
	if((r=link_id(bus,argv[0],id,sizeof(id))))return r;
	{
		char path[NETD_PATH_MAX];
		snprintf(path,sizeof(path),NETD_ROOT"/Links/%s",id);
		if(argc==2&&!strcmp(argv[1],"show")){
			ipcbus_result result={0};
			if(ipcbus_read_property(bus,path,"State",&result)<0)return errno;
			if(result.status<0)r=-result.status;
			else if(net_bus_to_json(result.value,&value))r=ENOMEM;
			else netctl_output(options,value);
			ipcbus_result_release(bus,&result);cJSON_Delete(value);return r;
		}
		if(argc==2&&(!strcmp(argv[1],"up")||!strcmp(argv[1],"down"))){
			args=cJSON_CreateObject();
			if(!args)return ENOMEM;
			cJSON_AddBoolToObject(args,"up",!strcmp(argv[1],"up"));
			r=operation_call(bus,options,path,"SetLink",args);
			cJSON_Delete(args);return r;
		}
		if(argc>=2&&!strcmp(argv[1],"set")){
			int i;
			if(argc==2||(argc-2)%2)return EINVAL;
			args=cJSON_CreateObject();
			if(!args)return ENOMEM;
			for(i=2;i+1<argc;i+=2){
				if(!strcmp(argv[i],"mtu"))cJSON_AddNumberToObject(args,"mtu",
					atof(argv[i+1]));
				else if(!strcmp(argv[i],"mac"))cJSON_AddStringToObject(args,
					"mac",argv[i+1]);
				else if(!strcmp(argv[i],"managed"))cJSON_AddBoolToObject(args,
					"managed",!strcmp(argv[i+1],"yes"));
				else{cJSON_Delete(args);return EINVAL;}
			}
			if(!args->child){cJSON_Delete(args);return EINVAL;}
			r=operation_call(bus,options,path,"SetLink",args);
			cJSON_Delete(args);return r;
		}
	}
	return EINVAL;
}

static int command_connect(int bus,const netctl_options*options,int argc,
	char**argv){
	char profile[NETD_ID_MAX],link[NETD_ID_MAX];
	cJSON*args=cJSON_CreateObject();int r;
	if(argc<1||!args)return EINVAL;
	if((r=profile_id(bus,argv[0],profile,sizeof(profile))))goto done;
	cJSON_AddStringToObject(args,"profile",profile);
	if(argc>=3&&!strcmp(argv[1],"dev")){
		if((r=link_id(bus,argv[2],link,sizeof(link))))goto done;
		cJSON_AddStringToObject(args,"link",link);
	}else if(argc!=1)r=EINVAL;
	if(!r)r=operation_call(bus,options,NETD_ROOT,"Connect",args);
done:cJSON_Delete(args);return r;
}

static int command_connection(const netctl_options*options,int bus,
	const char*id,const char*method){
	char path[NETD_PATH_MAX];cJSON*args=cJSON_CreateObject();int r;
	if(!args)return ENOMEM;
	snprintf(path,sizeof(path),NETD_ROOT"/Connections/%s",id);
	if(!strcmp(method,"Disconnect"))cJSON_AddBoolToObject(args,
		"inhibit_autoconnect",true);
	r=operation_call(bus,options,path,method,args);
	cJSON_Delete(args);return r;
}

static int command_profile(int bus,const netctl_options*options,int argc,
	char**argv){
	cJSON*root=NULL,*state=NULL,*args=NULL,*answer=NULL,*file=NULL;
	char id[NETD_ID_MAX];int r,expected;
	if(!argc)return EINVAL;
	if(!strcmp(argv[0],"list")){
		if((r=netctl_snapshot(bus,&root)))return r;
		netctl_output(options,cJSON_GetObjectItemCaseSensitive(root,"profiles"));
		cJSON_Delete(root);return 0;
	}
	if(!strcmp(argv[0],"import-unit")){
		if(argc!=2)return EINVAL;
		return import_unit(bus,options,argv[1]);
	}
	if(!strcmp(argv[0],"add")){
		if(argc!=3||strcmp(argv[1],"--file"))return EINVAL;
		if((r=load_json(argv[2],&file)))return r;
		if((r=root_state(bus,&state)))goto done;
		args=cJSON_CreateObject();
		if(!args){r=ENOMEM;goto done;}
		cJSON_AddItemToObject(args,"profile",file);file=NULL;
		cJSON_AddNumberToObject(args,"expected_revision",
			(double)net_json_int(state,"config_revision",1,1,INT_MAX));
		r=call_result(bus,NETD_ROOT,"AddProfile",args,&answer);
		if(!r)netctl_output(options,answer);
		goto done;
	}
	if(argc<2)return EINVAL;
	if((r=profile_id(bus,argv[1],id,sizeof(id))))return r;
	if(!strcmp(argv[0],"show")){
		args=cJSON_CreateObject();if(!args)return ENOMEM;
		cJSON_AddStringToObject(args,"profile",id);
		r=call_result(bus,NETD_ROOT,"GetProfile",args,&answer);
		if(!r)netctl_output(options,answer);
		goto done;
	}
	if((r=root_state(bus,&state)))goto done;
	expected=net_json_int(state,"config_revision",1,1,INT_MAX);
	args=cJSON_CreateObject();if(!args){r=ENOMEM;goto done;}
	if(!strcmp(argv[0],"delete")){
		bool disconnect=false;
		for(int i=2;i<argc;i++)if(!strcmp(argv[i],"--disconnect"))
			disconnect=true;
		cJSON_AddStringToObject(args,"profile",id);
		cJSON_AddNumberToObject(args,"expected_revision",expected);
		cJSON_AddBoolToObject(args,"disconnect",disconnect);
		r=call_result(bus,NETD_ROOT,"DeleteProfile",args,&answer);
		if(!r)netctl_output(options,answer);
	}else if(!strcmp(argv[0],"edit")){
		cJSON*get,*current=NULL;
		if(argc!=4||strcmp(argv[2],"--file")){r=EINVAL;goto done;}
		get=cJSON_CreateObject();if(!get){r=ENOMEM;goto done;}
		cJSON_AddStringToObject(get,"profile",id);
		r=call_result(bus,NETD_ROOT,"GetProfile",get,&current);
		cJSON_Delete(get);
		if(r)goto done;
		expected=net_json_int(current,"revision",expected,1,INT_MAX);
		cJSON_Delete(current);
		if((r=load_json(argv[3],&file)))goto done;
		if(cJSON_GetObjectItemCaseSensitive(file,"id"))
			cJSON_ReplaceItemInObjectCaseSensitive(file,"id",
				cJSON_CreateString(id));
		else cJSON_AddStringToObject(file,"id",id);
		cJSON_AddStringToObject(args,"profile",id);
		cJSON_AddItemToObject(args,"value",file);file=NULL;
		cJSON_AddNumberToObject(args,"expected_revision",expected);
		cJSON_AddBoolToObject(args,"apply",true);
		r=call_result(bus,NETD_ROOT,"UpdateProfile",args,&answer);
		if(!r)netctl_output(options,answer);
	}else r=EINVAL;
done:cJSON_Delete(root);cJSON_Delete(state);cJSON_Delete(args);
	cJSON_Delete(answer);cJSON_Delete(file);return r;
}

static int command_policy(int bus,const netctl_options*options,int argc,
	char**argv){
	cJSON*state=NULL,*args=NULL,*file=NULL,*answer=NULL;int r;
	if(argc==2&&!strcmp(argv[0],"show")){
		r=call_result(bus,NETD_ROOT,"GetPolicy",NULL,&answer);
		if(!r)netctl_output(options,answer);
		cJSON_Delete(answer);return r;
	}
	if(argc!=3||strcmp(argv[0],"set")||strcmp(argv[1],"--file"))return EINVAL;
	if((r=load_json(argv[2],&file)))return r;
	if((r=root_state(bus,&state)))goto done;
	args=cJSON_CreateObject();if(!args){r=ENOMEM;goto done;}
	cJSON_AddItemToObject(args,"value",file);file=NULL;
	cJSON_AddNumberToObject(args,"expected_revision",
		(double)net_json_int(state,"config_revision",1,1,INT_MAX));
	r=call_result(bus,NETD_ROOT,"SetPolicy",args,&answer);
	if(!r)netctl_output(options,answer);
done:cJSON_Delete(state);cJSON_Delete(args);cJSON_Delete(file);
	cJSON_Delete(answer);return r;
}

static void monitor_event(int bus,int sub,const ipcbus_message*msg,void*data){
	const netctl_options*options=data;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_EVENT){
		cJSON*value=NULL;
		if(!net_bus_to_json(msg->value,&value)){
			netctl_output(options,value);cJSON_Delete(value);
		}
	}
}

static int command_monitor(int bus,const netctl_options*options){
	int sub;struct sigaction action={.sa_handler=stop_monitor};
	sigaction(SIGINT,&action,NULL);sigaction(SIGTERM,&action,NULL);
	if((sub=ipcbus_subscribe(bus,NETD_ROOT,"Events",monitor_event,
		(netctl_options*)options))<0)return errno;
	monitoring=1;
	while(monitoring){
		struct pollfd pfd={.fd=bus,.events=POLLIN};
		if(poll(&pfd,1,-1)<0&&errno!=EINTR)return errno;
		if(ipcbus_poll(bus,0)<0&&errno!=EINTR)return errno;
	}
	ipcbus_close(sub);return 0;
}

int netctl_commands(const netctl_options*options,int argc,char**argv){
	int bus,r=0;
	if(argc<1)return netctl_fail(options,EINVAL,"command required");
	bus=ipcbus_create();
	if(bus<0)return netctl_fail(options,errno,"ipcbus");
	if(!strcmp(argv[0],"status"))
		r=argc==1?command_status(bus,options):EINVAL;
	else if(!strcmp(argv[0],"monitor"))r=command_monitor(bus,options);
	else if(!strcmp(argv[0],"link"))
		r=command_link(bus,options,argc-1,argv+1);
	else if(!strcmp(argv[0],"connect"))
		r=command_connect(bus,options,argc-1,argv+1);
	else if(!strcmp(argv[0],"disconnect")||!strcmp(argv[0],"renew")){
		if(argc!=2)r=EINVAL;
		else r=command_connection(options,bus,argv[1],
			!strcmp(argv[0],"renew")?"Renew":"Disconnect");
	}else if(!strcmp(argv[0],"profile"))
		r=command_profile(bus,options,argc-1,argv+1);
	else if(!strcmp(argv[0],"policy"))
		r=command_policy(bus,options,argc-1,argv+1);
	else if(!strcmp(argv[0],"reload")&&argc==1){
		cJSON*answer=NULL;
		r=call_result(bus,NETD_ROOT,"Reload",NULL,&answer);
		if(!r)netctl_output(options,answer);
		cJSON_Delete(answer);
	}else if(!strcmp(argv[0],"child")&&argc==3&&!strcmp(argv[1],"restart")){
		cJSON*args=cJSON_CreateObject();if(!args)r=ENOMEM;
		else{
			cJSON_AddStringToObject(args,"kind",argv[2]);
			r=operation_call(bus,options,NETD_ROOT,"RestartChild",args);
			cJSON_Delete(args);
		}
	}else if(!strcmp(argv[0],"cancel")&&argc==2){
		char path[NETD_PATH_MAX];cJSON*answer=NULL;
		snprintf(path,sizeof(path),NETD_ROOT"/Operations/%s",argv[1]);
		r=call_result(bus,path,"Cancel",NULL,&answer);
		if(!r)netctl_output(options,answer);
		cJSON_Delete(answer);
	}else if(!strcmp(argv[0],"wifi"))
		r=netctl_wifi(bus,options,argc-1,argv+1);
	else if(!strcmp(argv[0],"dhcp-server"))
		r=netctl_dhcp_server(bus,options,argc-1,argv+1);
	else if(!strcmp(argv[0],"dns"))
		r=netctl_dns(bus,options,argc-1,argv+1);
	else if(!strcmp(argv[0],"modem"))
		r=netctl_modem(bus,options,argc-1,argv+1);
	else if(!strcmp(argv[0],"airplane"))
		r=EOPNOTSUPP;
	else r=EINVAL;
	ipcbus_destroy(bus);
	if(r)return netctl_fail(options,r,r==EOPNOTSUPP?
		"not supported by the running manager":NULL);
	return 0;
}
