/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netctl.h"

#define NETD_ROOT "/system/network"

static int read_state(int bus,cJSON**out){
	ipcbus_result result={0};
	int r=0;
	if(ipcbus_read_property(bus,NETD_ROOT"/Dhcp","State",&result)<0)
		return errno;
	if(result.status<0)r=-result.status;
	else if(net_bus_to_json(result.value,out))r=ENOMEM;
	ipcbus_result_release(bus,&result);
	return r;
}

static int revision(int bus,int*out){
	cJSON*root=NULL;
	int r;
	if((r=netctl_snapshot(bus,&root)))return r;
	*out=net_json_int(cJSON_GetObjectItemCaseSensitive(root,"root"),
		"config_revision",0,0,INT_MAX);
	if(*out<=0)r=ENODATA;
	cJSON_Delete(root);
	return r;
}

static int load_json(const char*path,cJSON**out){
	int fd=STDIN_FILENO;
	char*buffer=calloc(1,256U*1024U+1);
	size_t used=0;
	int r=0;
	if(!buffer)return ENOMEM;
	if(strcmp(path,"-")){
		if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0){
			r=errno;
			goto done;
		}
	}
	while(used<256U*1024U){
		ssize_t got=read(fd,buffer+used,256U*1024U-used);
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

static int dhcp_list(int bus,const netctl_options*options){
	cJSON*state=NULL,*servers;
	int r=read_state(bus,&state);
	if(r)return r;
	servers=cJSON_GetObjectItemCaseSensitive(state,"servers");
	if(!servers)servers=cJSON_CreateArray();
	netctl_output(options,servers);
	if(servers!=cJSON_GetObjectItemCaseSensitive(state,"servers"))
		cJSON_Delete(servers);
	cJSON_Delete(state);
	return 0;
}

static int dhcp_enable(int bus,const netctl_options*options,const char*file){
	cJSON*value=NULL,*args=NULL,*answer=NULL;
	int rev,r;
	if((r=load_json(file,&value)))return r;
	if((r=revision(bus,&rev)))goto done;
	if(!(args=cJSON_CreateObject())){r=ENOMEM;goto done;}
	cJSON_AddItemToObject(args,"value",value);value=NULL;
	cJSON_AddNumberToObject(args,"expected_revision",rev);
	if((r=call(bus,NETD_ROOT,"ConfigureDhcpServer",args,&answer)))goto done;
	netctl_output(options,answer);
done:
	cJSON_Delete(answer);
	cJSON_Delete(args);
	cJSON_Delete(value);
	return r;
}

static int dhcp_disable(int bus,const netctl_options*options,const char*id){
	cJSON*args=NULL,*answer=NULL;
	int rev,r;
	if((r=revision(bus,&rev)))return r;
	if(!(args=cJSON_CreateObject()))return ENOMEM;
	cJSON_AddStringToObject(args,"id",id);
	cJSON_AddNumberToObject(args,"expected_revision",rev);
	if((r=call(bus,NETD_ROOT,"DisableDhcpServer",args,&answer)))goto done;
	netctl_output(options,answer);
done:
	cJSON_Delete(answer);
	cJSON_Delete(args);
	return r;
}

static int dhcp_leases(int bus,const netctl_options*options,const char*id){
	char path[NETD_PATH_MAX];
	ipcbus_result answer={0};
	ipcbus_shm_ref ref;
	void*map=NULL;
	cJSON*list=NULL,*result=NULL;
	int r=0;
	snprintf(path,sizeof(path),NETD_ROOT"/Dhcp/Servers/%s",id);
	if(ipcbus_call_method(bus,path,"Leases",NULL,&answer)<0)return errno;
	if(answer.status<0){r=-answer.status;goto done;}
	if(!ipcbus_view_shm(ipcbus_view_get(answer.value,"data"),&ref)){
		r=ENODATA;
		goto done;
	}
	if(ipcbus_shm_map(&ref,false,&map)<0){r=errno;goto done;}
	if(net_bus_to_json(ipcbus_view_root(map,ref.size,NULL),&list)){
		r=ENOMEM;
		goto done;
	}
	if(!(result=cJSON_CreateObject())){r=ENOMEM;goto done;}
	cJSON_AddItemToObject(result,"server",cJSON_CreateString(id));
	cJSON_AddItemToObject(result,"leases",list);list=NULL;
	netctl_output(options,result);
done:
	cJSON_Delete(result);
	cJSON_Delete(list);
	if(map)ipcbus_shm_unmap(&ref,map);
	ipcbus_result_release(bus,&answer);
	return r;
}

int netctl_dhcp_server(int bus,const netctl_options*options,int argc,
	char**argv){
	if(argc<1)return EINVAL;
	if(!strcmp(argv[0],"list"))return argc==1?dhcp_list(bus,options):EINVAL;
	if(!strcmp(argv[0],"enable"))
		return argc==3&&!strcmp(argv[1],"--file")?
			dhcp_enable(bus,options,argv[2]):EINVAL;
	if(!strcmp(argv[0],"disable"))
		return argc==2?dhcp_disable(bus,options,argv[1]):EINVAL;
	if(!strcmp(argv[0],"leases"))
		return argc==2?dhcp_leases(bus,options,argv[1]):EINVAL;
	return EOPNOTSUPP;
}
