/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netctl.h"

#define NETD_ROOT "/system/network"
#define DNS_INPUT_MAX (256U*1024U)

static int call(int bus,const char*path,const char*name,cJSON*args,
	cJSON**out){
	ipcbus_value*value=NULL;
	ipcbus_result answer={0};
	int r;
	if(args&&(r=net_json_to_bus(args,&value)))return r;
	if(ipcbus_call_method(bus,path,name,value,&answer)<0)r=errno;
	else if(answer.status<0)r=-answer.status;
	else if(out&&net_bus_to_json(answer.value,out))r=ENOMEM;
	else r=0;
	ipcbus_value_free(value);
	ipcbus_result_release(bus,&answer);
	return r;
}

static int load_json(const char*path,cJSON**out){
	int fd=STDIN_FILENO,r=0;
	char*buffer=calloc(1,DNS_INPUT_MAX+1);
	size_t used=0;
	if(!buffer)return ENOMEM;
	if(strcmp(path,"-")){
		struct stat st;
		if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0){
			r=errno;
			goto done;
		}
		if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)){
			r=errno?:EINVAL;
			goto done;
		}
	}
	while(used<DNS_INPUT_MAX){
		ssize_t got=read(fd,buffer+used,DNS_INPUT_MAX-used);
		if(got<0){
			if(errno==EINTR)continue;
			r=errno;
			goto done;
		}
		if(!got)break;
		used+=(size_t)got;
	}
	if(!(*out=net_json_load(buffer,used)))r=EINVAL;
done:
	if(fd!=STDIN_FILENO)close(fd);
	free(buffer);
	return r;
}

static int snapshot(int bus,cJSON**out){
	return netctl_snapshot(bus,out);
}

static int dns_status(int bus,const netctl_options*options){
	ipcbus_result result={0};
	cJSON*value=NULL;
	int r=0;
	if(ipcbus_read_property(bus,NETD_ROOT"/Dns","State",&result)>=0&&
	   result.status>=0&&!net_bus_to_json(result.value,&value)){
		ipcbus_result_release(bus,&result);
		netctl_output(options,value);
		cJSON_Delete(value);
		return 0;
	}
	ipcbus_result_release(bus,&result);
	{
		cJSON*root=NULL;
		if((r=snapshot(bus,&root)))return r;
		value=cJSON_GetObjectItemCaseSensitive(root,"dns");
		if(cJSON_IsObject(value))netctl_output(options,value);
		else r=EOPNOTSUPP;
		cJSON_Delete(root);
	}
	return r;
}

static const char*link_id(cJSON*root,const char*name){
	cJSON*links=cJSON_GetObjectItemCaseSensitive(root,"links");
	if(!cJSON_IsArray(links))return NULL;
	for(cJSON*item=links->child;item;item=item->next){
		if(!strcmp(net_json_string(item,"id",""),name)||
		   !strcmp(net_json_string(item,"name",""),name))
			return net_json_string(item,"id",NULL);
	}
	return NULL;
}

static int dns_resolve(int bus,const netctl_options*options,int argc,
	char**argv){
	const char*name=argv[0],*type="A",*link=NULL;
	bool search=true;
	cJSON*args=NULL,*answer=NULL,*root=NULL;
	char id[NETD_ID_MAX];
	int r;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--type")&&i+1<argc)type=argv[++i];
		else if(!strncmp(argv[i],"--type=",7))type=argv[i]+7;
		else if(!strcmp(argv[i],"--link")&&i+1<argc)link=argv[++i];
		else if(!strncmp(argv[i],"--link=",7))link=argv[i]+7;
		else if(!strcmp(argv[i],"--absolute"))search=false;
		else return EINVAL;
	}
	if(link){
		const char*resolved;
		if((r=snapshot(bus,&root)))return r;
		resolved=link_id(root,link);
		if(!resolved)r=ENOENT;
		else strlcpy(id,resolved,sizeof(id));
		cJSON_Delete(root);
		if(r)return r;
		link=id;
	}
	if(!(args=cJSON_CreateObject()))return ENOMEM;
	cJSON_AddStringToObject(args,"name",name);
	cJSON_AddStringToObject(args,"type",type);
	cJSON_AddBoolToObject(args,"search",search);
	if(link)cJSON_AddStringToObject(args,"link",link);
	r=call(bus,NETD_ROOT"/Dns","Resolve",args,&answer);
	if(!r)netctl_output(options,answer);
	cJSON_Delete(answer);
	cJSON_Delete(args);
	return r;
}

static int dns_flush(int bus,const netctl_options*options,int argc,
	char**argv){
	const char*name=NULL,*link=NULL;
	cJSON*args=NULL,*answer=NULL,*root=NULL;
	char id[NETD_ID_MAX];
	int r;
	if(argc&&argv[0][0]!='-')name=argv[0];
	for(int i=name?1:0;i<argc;i++){
		if(!strcmp(argv[i],"--link")&&i+1<argc)link=argv[++i];
		else if(!strncmp(argv[i],"--link=",7))link=argv[i]+7;
		else return EINVAL;
	}
	if(link){
		const char*resolved;
		if((r=snapshot(bus,&root)))return r;
		resolved=link_id(root,link);
		if(!resolved)r=ENOENT;
		else strlcpy(id,resolved,sizeof(id));
		cJSON_Delete(root);
		if(r)return r;
		link=id;
	}
	if(!(args=cJSON_CreateObject()))return ENOMEM;
	if(name)cJSON_AddStringToObject(args,"name",name);
	if(link)cJSON_AddStringToObject(args,"link",link);
	r=call(bus,NETD_ROOT,"FlushDns",args,&answer);
	if(!r)netctl_output(options,answer);
	cJSON_Delete(answer);
	cJSON_Delete(args);
	return r;
}

static int dns_set(int bus,const netctl_options*options,int argc,char**argv){
	const char*profile=argv[0],*file=NULL;
	cJSON*input=NULL,*root=NULL,*args=NULL,*answer=NULL,*profiles;
	char id[NETD_ID_MAX];
	int revision=0,r;
	id[0]=0;
	if(argc!=3||strcmp(argv[1],"--file"))return EINVAL;
	file=argv[2];
	if((r=load_json(file,&input)))return r;
	if(!cJSON_IsObject(input)){r=EINVAL;goto done;}
	if((r=snapshot(bus,&root)))goto done;
	profiles=cJSON_GetObjectItemCaseSensitive(root,"profiles");
	if(!cJSON_IsArray(profiles)){r=EINVAL;goto done;}
	for(cJSON*item=profiles->child;item;item=item->next){
		if(!strcmp(net_json_string(item,"id",""),profile)||
		   !strcmp(net_json_string(item,"name",""),profile)){
			strlcpy(id,net_json_string(item,"id",""),sizeof(id));
			break;
		}
	}
	if(!id[0]){r=ENOENT;goto done;}
	revision=net_json_int(cJSON_GetObjectItemCaseSensitive(root,"root"),
		"config_revision",0,0,INT_MAX);
	if(revision<=0){r=ENODATA;goto done;}
	if(!(args=cJSON_Duplicate(input,1))){r=ENOMEM;goto done;}
	cJSON_DeleteItemFromObjectCaseSensitive(args,"profile");
	cJSON_DeleteItemFromObjectCaseSensitive(args,"expected_revision");
	cJSON_AddStringToObject(args,"profile",id);
	cJSON_AddNumberToObject(args,"expected_revision",revision);
	r=call(bus,NETD_ROOT,"SetDns",args,&answer);
	if(!r)netctl_output(options,answer);
done:
	cJSON_Delete(answer);
	cJSON_Delete(args);
	cJSON_Delete(root);
	cJSON_Delete(input);
	return r;
}

int netctl_dns(int bus,const netctl_options*options,int argc,char**argv){
	if(argc<1)return EINVAL;
	if(!strcmp(argv[0],"status"))return argc==1?dns_status(bus,options):EINVAL;
	if(!strcmp(argv[0],"resolve")){
		if(argc<2)return EINVAL;
		return dns_resolve(bus,options,argc-1,argv+1);
	}
	if(!strcmp(argv[0],"flush"))return dns_flush(bus,options,argc-1,argv+1);
	if(!strcmp(argv[0],"set")){
		if(argc<2)return EINVAL;
		return dns_set(bus,options,argc-1,argv+1);
	}
	return EOPNOTSUPP;
}
