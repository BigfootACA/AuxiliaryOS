/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netctl.h"

#define NETD_ROOT "/system/network"

static int wifi_call(int bus,const char*path,const char*name,
	const ipcbus_value*args,cJSON**out){
	ipcbus_result answer={0};
	int r;
	if(ipcbus_call_method(bus,path,name,args,&answer)<0)return errno;
	if(answer.status<0)r=-answer.status;
	else if(out&&net_bus_to_json(answer.value,out))r=ENOMEM;
	else r=0;
	ipcbus_result_release(bus,&answer);
	return r;
}

static cJSON*link_by_name(cJSON*root,const char*name){
	cJSON*links=cJSON_GetObjectItemCaseSensitive(root,"links");
	for(cJSON*item=links?links->child:NULL;item;item=item->next)
		if(!strcmp(net_json_string(item,"id",""),name)||
		   !strcmp(net_json_string(item,"name",""),name))return item;
	return NULL;
}

static cJSON*radio_find(cJSON*root,const char*name){
	cJSON*radios=cJSON_GetObjectItemCaseSensitive(root,"radios");
	cJSON*link=link_by_name(root,name);
	const char*link_id=link?net_json_string(link,"id",""):name;
	for(cJSON*item=radios?radios->child:NULL;item;item=item->next)
		if(!strcmp(net_json_string(item,"id",""),name)||
		   !strcmp(net_json_string(item,"link",""),link_id))return item;
	return NULL;
}

static cJSON*profile_find(cJSON*root,const char*name){
	cJSON*profiles=cJSON_GetObjectItemCaseSensitive(root,"profiles");
	cJSON*found=NULL;
	for(cJSON*item=profiles?profiles->child:NULL;item;item=item->next){
		if(!strcmp(net_json_string(item,"id",""),name))return item;
		if(!strcmp(net_json_string(item,"name",""),name)){
			if(found)return (cJSON*)(uintptr_t)EEXIST;
			found=item;
		}
	}
	return found;
}

static int radio_path(int bus,const char*name,char*path,size_t size){
	cJSON*root=NULL,*radio;
	int r;
	if((r=netctl_snapshot(bus,&root)))return r;
	radio=radio_find(root,name);
	if(!radio)r=ENODEV;
	else snprintf(path,size,NETD_ROOT"/Wifi/%s",
		net_json_string(radio,"id",""));
	cJSON_Delete(root);
	return r;
}

static int profile_id(int bus,const char*name,char*id,size_t size,
	int*revision){
	cJSON*root=NULL,*profile;
	int r;
	if((r=netctl_snapshot(bus,&root)))return r;
	profile=profile_find(root,name);
	if(profile==(cJSON*)(uintptr_t)EEXIST)r=EEXIST;
	else if(!profile)r=ENOENT;
	else{
		strlcpy(id,net_json_string(profile,"id",""),size);
		if(revision){
			cJSON*state=cJSON_GetObjectItemCaseSensitive(root,"root");
			*revision=net_json_int(state,"config_revision",0,0,INT_MAX);
		}
	}
	cJSON_Delete(root);
	return r;
}

static int wifi_operation(const netctl_options*options,int bus,cJSON*answer){
	const char*operation=net_json_string(answer,"operation",NULL);
	int r;
	if(!options->wait||!operation||strncmp(operation,NETD_ROOT"/",
	   strlen(NETD_ROOT"/")))return 0;
	if((r=netctl_wait(bus,options,operation)))return r;
	netctl_output(options,answer);
	return 0;
}

static int wifi_list(int bus,const netctl_options*options){
	cJSON*root=NULL,*radios,*empty=NULL;
	int r;
	if((r=netctl_snapshot(bus,&root)))return r;
	radios=cJSON_GetObjectItemCaseSensitive(root,"radios");
	if(!radios){
		if(!(empty=cJSON_CreateArray()))r=ENOMEM;
		else radios=empty;
	}
	if(!r)netctl_output(options,radios);
	cJSON_Delete(empty);
	cJSON_Delete(root);
	return r;
}

static int parse_frequencies(const char*text,ipcbus_value*array){
	char copy[512],*save=NULL;
	if(!text||!*text||strlen(text)>=sizeof(copy))return EINVAL;
	strlcpy(copy,text,sizeof(copy));
	for(char*item=strtok_r(copy,",",&save);item;item=strtok_r(NULL,",",&save)){
		char*end;
		long value;
		errno=0;value=strtol(item,&end,10);
		if(errno||*end||value<=0||value>100000||
		   ipcbus_value_append(array,ipcbus_value_int(value))<0)return EINVAL;
	}
	return 0;
}

static int wifi_scan(int bus,const netctl_options*options,const char*path,
	int argc,char**argv){
	ipcbus_value*args=ipcbus_value_map(),*frequencies=ipcbus_value_array();
	uint8_t ssid[32];
	size_t ssid_len=0;
	const char*ssid_hex=NULL,*frequency_text=NULL;
	bool passive=false,have_frequency=false;
	cJSON*answer=NULL;
	int r=0;
	if(!args||!frequencies){r=ENOMEM;goto done;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--ssid-hex")&&i+1<argc)ssid_hex=argv[++i];
		else if(!strcmp(argv[i],"--passive"))passive=true;
		else if(!strcmp(argv[i],"--freq")&&i+1<argc){
			frequency_text=argv[++i];have_frequency=true;
		}else{r=EINVAL;goto done;}
	}
	if(ssid_hex){
		if((r=net_hex_decode(ssid_hex,ssid,sizeof(ssid),&ssid_len))||
		   !ssid_len||ssid_len>sizeof(ssid)){r=r?:EINVAL;goto done;}
		if(ipcbus_value_set(args,"ssid",ipcbus_value_blob(ssid,ssid_len))<0){
			r=ENOMEM;goto done;
		}
	}
	if(have_frequency&&(r=parse_frequencies(frequency_text,frequencies)))goto done;
	if(ipcbus_value_set(args,"active",ipcbus_value_bool(!passive))<0||
	   ipcbus_value_set(args,"frequencies",frequencies)<0){r=ENOMEM;goto done;}
	frequencies=NULL;
	if((r=wifi_call(bus,path,"Scan",args,&answer)))goto done;
	if((r=wifi_operation(options,bus,answer)))goto done;
	if(!options->wait)netctl_output(options,answer);
done:
	ipcbus_value_free(frequencies);
	ipcbus_value_free(args);
	cJSON_Delete(answer);
	return r;
}

static int wifi_results(int bus,const netctl_options*options,const char*path){
	ipcbus_result answer={0};
	ipcbus_shm_ref ref;
	void*map=NULL;
	cJSON*list=NULL,*result=NULL;
	int r=0;
	if(ipcbus_call_method(bus,path,"ScanResults",NULL,&answer)<0)return errno;
	if(answer.status<0){r=-answer.status;goto done;}
	if(!ipcbus_view_shm(ipcbus_view_get(answer.value,"results"),&ref)){
		r=ENODATA;goto done;
	}
	if(ipcbus_shm_map(&ref,false,&map)<0){r=errno;goto done;}
	if(net_bus_to_json(ipcbus_view_root(map,ref.size,NULL),&list)){
		r=ENOMEM;goto done;
	}
	if(!(result=cJSON_CreateObject())){r=ENOMEM;goto done;}
	{
		int64_t version=0,generation=0;
		ipcbus_view_int(ipcbus_view_get(answer.value,"version"),&version);
		ipcbus_view_int(ipcbus_view_get(answer.value,"generation"),&generation);
		cJSON_AddNumberToObject(result,"version",(double)version);
		cJSON_AddNumberToObject(result,"generation",(double)generation);
	}
	cJSON_AddItemToObject(result,"results",list);list=NULL;
	netctl_output(options,result);
done:
	cJSON_Delete(result);
	cJSON_Delete(list);
	if(map)ipcbus_shm_unmap(&ref,map);
	ipcbus_result_release(bus,&answer);
	return r;
}

static int wifi_connect(int bus,const netctl_options*options,const char*path,
	const char*name){
	ipcbus_value*args=NULL;
	cJSON*answer=NULL;
	char id[NETD_ID_MAX];
	int r;
	if((r=profile_id(bus,name,id,sizeof(id),NULL)))return r;
	if(!(args=ipcbus_value_map()))return ENOMEM;
	if(ipcbus_value_set(args,"profile",ipcbus_value_string(id))<0)r=ENOMEM;
	else r=wifi_call(bus,path,"Connect",args,&answer);
	ipcbus_value_free(args);
	if(!r)r=wifi_operation(options,bus,answer);
	if(!r&&!options->wait)netctl_output(options,answer);
	cJSON_Delete(answer);
	return r;
}

static int wifi_disconnect(int bus,const netctl_options*options,
	const char*path){
	cJSON*answer=NULL;
	int r;
	if((r=wifi_call(bus,path,"Disconnect",NULL,&answer)))return r;
	if((r=wifi_operation(options,bus,answer)))goto done;
	if(!options->wait)netctl_output(options,answer);
done:
	cJSON_Delete(answer);
	return r;
}

static int wifi_forget(int bus,const netctl_options*options,const char*path,
	const char*name){
	ipcbus_value*args=NULL;
	cJSON*answer=NULL;
	char id[NETD_ID_MAX];
	int revision,r;
	if((r=profile_id(bus,name,id,sizeof(id),&revision)))return r;
	if(!(args=ipcbus_value_map()))return ENOMEM;
	if(ipcbus_value_set(args,"profile",ipcbus_value_string(id))<0||
	   ipcbus_value_set(args,"expected_revision",ipcbus_value_int(revision))<0)
		r=ENOMEM;
	else r=wifi_call(bus,path,"Forget",args,&answer);
	ipcbus_value_free(args);
	if(!r)r=wifi_operation(options,bus,answer);
	if(!r&&!options->wait)netctl_output(options,answer);
	cJSON_Delete(answer);
	return r;
}

static int wifi_credential(int bus,const netctl_options*options,
	const char*path,int argc,char**argv){
	ipcbus_value*args=NULL;
	cJSON*answer=NULL;
	uint8_t value[255];
	char id[NETD_ID_MAX],type[16]="passphrase";
	size_t length=0;
	int fd=-1,revision,r;
	bool persist=true;
	if(!argc)return EINVAL;
	if((r=profile_id(bus,argv[0],id,sizeof(id),&revision)))return r;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--type")&&i+1<argc){
			strlcpy(type,argv[++i],sizeof(type));
		}else if(!strcmp(argv[i],"--fd")&&i+1<argc){
			char*end;
			long parsed;
			errno=0;parsed=strtol(argv[++i],&end,10);
			if(errno||*end||parsed<0||parsed>INT_MAX)return EINVAL;
			fd=(int)parsed;
		}else if(!strcmp(argv[i],"--ephemeral"))persist=false;
		else return EINVAL;
	}
	if(strcmp(type,"passphrase")&&strcmp(type,"pmk"))return EINVAL;
	if((r=netctl_read_secret(fd,!strcmp(type,"pmk"),value,sizeof(value),
	   &length)))goto done;
	if(!strcmp(type,"pmk")&&length!=32){r=EINVAL;goto done;}
	if(!(args=ipcbus_value_map())){r=ENOMEM;goto done;}
	if(ipcbus_value_set(args,"profile",ipcbus_value_string(id))<0||
	   ipcbus_value_set(args,"type",ipcbus_value_string(type))<0||
	   ipcbus_value_set(args,"value",ipcbus_value_blob(value,length))<0||
	   ipcbus_value_set(args,"persist",ipcbus_value_bool(persist))<0||
	   ipcbus_value_set(args,"expected_revision",ipcbus_value_int(revision))<0)
		r=ENOMEM;
	else r=wifi_call(bus,path,"SetCredential",args,&answer);
	if(!r)netctl_output(options,answer);
done:
	memset(value,0,sizeof(value));
	ipcbus_value_free(args);
	cJSON_Delete(answer);
	return r;
}

int netctl_wifi(int bus,const netctl_options*options,int argc,char**argv){
	char path[NETD_PATH_MAX];
	const char*command;
	int r;
	if(argc<1)return EINVAL;
	if(!strcmp(argv[0],"list"))return argc==1?wifi_list(bus,options):EINVAL;
	if(argc<2)return EINVAL;
	if((r=radio_path(bus,argv[0],path,sizeof(path))))return r;
	command=argv[1];argc-=2;argv+=2;
	if(!strcmp(command,"scan"))return wifi_scan(bus,options,path,argc,argv);
	if(!strcmp(command,"results"))return argc?EINVAL:wifi_results(bus,options,path);
	if(!strcmp(command,"connect"))return argc==1?
		wifi_connect(bus,options,path,argv[0]):EINVAL;
	if(!strcmp(command,"disconnect"))return argc?EINVAL:
		wifi_disconnect(bus,options,path);
	if(!strcmp(command,"forget"))return argc==1?
		wifi_forget(bus,options,path,argv[0]):EINVAL;
	if(!strcmp(command,"credential"))
		return wifi_credential(bus,options,path,argc,argv);
	return EOPNOTSUPP;
}
