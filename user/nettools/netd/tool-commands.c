/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

#define RFKILL_BUS "/kernel/radio/rfkill"
#define BLUETOOTH_BUS "/system/bluetooth"
#define TOOL_ROOT "/kernel/link"

static netd_link*link_arg(netd*n,const char*text){
	netd_link*link=netd_link_find(n,text);
	if(link)return link;
	if(!text)return NULL;
	for(size_t i=0;i<n->nlinks;i++)
		if(n->links[i].present&&!strcmp(n->links[i].name,text))
			return &n->links[i];
	return NULL;
}

static netd_link*link_name(netd*n,const char*name){
	if(!name)return NULL;
	for(size_t i=0;i<n->nlinks;i++)
		if(n->links[i].present&&!strcmp(n->links[i].name,name))
			return &n->links[i];
	return NULL;
}

static int bus_call(netd*n,const char*path,const char*name,const cJSON*args,
	ipcbus_result*result){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	if(args&&net_json_write(&w,args)<0)r=EINVAL;
	else if(ipcbus_call_method_writer(n->bus,path,name,&w,
		result)<0)r=errno;
	else r=result->status<0?-result->status:0;
	ipcbus_writer_fini(&w);
	return r;
}

static int kernel_call(netd*n,const char*name,const cJSON*args,
	ipcbus_result*result){
	return bus_call(n,NETD_KERNEL_BUS,name,args,result);
}

static int operation_result(netd*n,ipcbus_call*call,const char*connection,
	const char*extra_name,const char*extra_value){
	char operation[NETD_PATH_MAX];
	cJSON*value=cJSON_CreateObject();
	int r;
	if(!value)return netd_call_error(call,ENOMEM,"operation");
	if((r=netd_operation(n,connection,"done",operation,sizeof(operation)))){
		cJSON_Delete(value);
		return netd_call_error(call,r,"operation");
	}
	cJSON_AddStringToObject(value,"operation",operation);
	if(extra_name&&extra_value)
		cJSON_AddStringToObject(value,extra_name,extra_value);
	r=netd_call_reply(call,value);
	cJSON_Delete(value);
	return r;
}

static int kernel_object(cJSON*args,netd_link*link){
	cJSON*kernel=cJSON_CreateObject();
	if(!kernel)return ENOMEM;
	cJSON_AddNumberToObject(kernel,"ifindex",link->kernel.ifindex);
	cJSON_AddNumberToObject(kernel,"incarnation",link->kernel.incarnation);
	cJSON_AddItemToObject(args,"kernel",kernel);
	return 0;
}

int netd_method_EditLink(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	static const char*const keys[]={"link","addresses","routes","up","mtu","mac"};
	netd*n=data;
	cJSON*request=NULL,*network=NULL;
	netd_link*link;
	char operation[NETD_PATH_MAX];
	int r;
	(void)bus;
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"network administration required");
	if(net_bus_to_json(msg->value,&request)||!cJSON_IsObject(request))
		{r=EINVAL;goto done;}
	if(!net_view_key_allowed(msg->value,keys,ARRAY_SIZE(keys))){
		r=EINVAL;goto done;
	}
	link=link_arg(n,net_json_string(request,"link",NULL));
	if(!link){r=ENOENT;goto done;}
	if(cJSON_GetArraySize(request)==1){r=EINVAL;goto done;}
	network=cJSON_CreateObject();
	if(!network){r=ENOMEM;goto done;}
	if(cJSON_GetObjectItemCaseSensitive(request,"up"))
		cJSON_AddBoolToObject(network,"up",
			net_json_bool(request,"up",link->admin_up));
	else cJSON_AddBoolToObject(network,"up",link->admin_up);
	if(cJSON_GetObjectItemCaseSensitive(request,"mtu"))
		cJSON_AddNumberToObject(network,"mtu",
			net_json_int(request,"mtu",(int)link->mtu,68,65535));
	if(cJSON_GetObjectItemCaseSensitive(request,"mac"))
		cJSON_AddStringToObject(network,"mac",
			net_json_string(request,"mac",""));
	{
		cJSON*addresses=cJSON_GetObjectItemCaseSensitive(request,"addresses");
		cJSON*routes=cJSON_GetObjectItemCaseSensitive(request,"routes");
		cJSON*empty;
		if(!addresses){
			if(!(empty=cJSON_CreateArray())){r=ENOMEM;goto done;}
			addresses=empty;
		}else{
			empty=NULL;
			addresses=cJSON_Duplicate(addresses,1);
			if(!addresses){r=ENOMEM;goto done;}
		}
		cJSON_AddItemToObject(network,"addresses",addresses);
		if(!routes){
			if(!(empty=cJSON_CreateArray())){r=ENOMEM;goto done;}
			routes=empty;
		}else{
			routes=cJSON_Duplicate(routes,1);
			if(!routes){r=ENOMEM;goto done;}
		}
		cJSON_AddItemToObject(network,"routes",routes);
	}
	if((r=netd_manual_connection(n,link,network,operation,sizeof(operation))))
		goto done;
	r=operation_result(n,call,link->connection,"connection",link->connection);
done:
	cJSON_Delete(request);
	cJSON_Delete(network);
	return r?netd_call_error(call,r,"edit link"):r;
}

int netd_method_CreateLink(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	ipcbus_result result={0};
	const char*kind=NULL,*name=NULL;
	cJSON*args=NULL;
	netd*n=data;
	netd_link*link;
	int r;
	(void)bus;
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"network administration required");
	kind=ipcbus_view_string(ipcbus_view_get(msg->value,"kind"),NULL);
	name=ipcbus_view_string(ipcbus_view_get(msg->value,"name"),NULL);
	if(!kind||!name||!*name)return netd_call_error(call,EINVAL,"create link");
	if(net_bus_to_json(msg->value,&args))return netd_call_error(call,ENOMEM,
		"create link");
	r=kernel_call(n,"LinkCreate",args,&result);
	ipcbus_result_release(n->bus,&result);
	cJSON_Delete(args);
	if(r)return netd_call_error(call,r,"create link");
	if((r=netd_snapshot(n)))return netd_call_error(call,r,"create link");
	link=link_name(n,name);
	if(!link)return netd_call_error(call,ENOENT,"created link");
	return operation_result(n,call,link->id,"link",link->id);
}

int netd_method_DeleteLink(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	ipcbus_result result={0};
	netd*n=data;
	netd_link*link=link_arg(n,ipcbus_view_string(ipcbus_view_get(
		msg->value,"link"),NULL));
	cJSON*args=NULL;
	netd_connection*c;
	int r;
	(void)bus;
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"network administration required");
	if(!link)return netd_call_error(call,ENOENT,"link not found");
	if((c=netd_connection_by_link(n,link->id)))
		(void)netd_stop_connection(n,c,true,NULL,0);
	args=cJSON_CreateObject();
	if(!args)return netd_call_error(call,ENOMEM,"delete link");
	cJSON_AddStringToObject(args,"name",link->name);
	r=kernel_call(n,"LinkDelete",args,&result);
	ipcbus_result_release(n->bus,&result);
	cJSON_Delete(args);
	if(!r)(void)netd_snapshot(n);
	return r?netd_call_error(call,r,"delete link"):
		operation_result(n,call,link->id,"link",link->id);
}

int netd_method_SetMaster(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	ipcbus_result result={0};
	netd*n=data;
	netd_link*link=link_arg(n,ipcbus_view_string(ipcbus_view_get(
		msg->value,"link"),NULL));
	const char*master_id=ipcbus_view_string(ipcbus_view_get(msg->value,
		"master"),NULL);
	netd_link*master=master_id?link_arg(n,master_id):NULL;
	cJSON*args=NULL;
	int r;
	(void)bus;
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"network administration required");
	if(!link||(master_id&&!master))
		return netd_call_error(call,ENOENT,"link not found");
	args=cJSON_CreateObject();
	if(!args)return netd_call_error(call,ENOMEM,"set master");
	cJSON_AddStringToObject(args,"name",link->name);
	if(master)cJSON_AddStringToObject(args,"master",master->name);
	r=kernel_call(n,"LinkMaster",args,&result);
	ipcbus_result_release(n->bus,&result);
	cJSON_Delete(args);
	if(!r)(void)netd_snapshot(n);
	return r?netd_call_error(call,r,"set master"):
		operation_result(n,call,link->id,NULL,NULL);
}

int netd_method_LinkFdb(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	netd*n=data;
	netd_link*link=link_arg(n,ipcbus_view_string(ipcbus_view_get(
		msg->value,"link"),NULL));
	ipcbus_result result={0};
	ipcbus_writer w;
	const void*encoded;
	size_t length;
	cJSON*args=NULL;
	int r;
	(void)bus;
	if(!link)return netd_call_error(call,ENOENT,"link not found");
	args=cJSON_CreateObject();
	if(!args)return netd_call_error(call,ENOMEM,"link fdb");
	cJSON_AddStringToObject(args,"name",link->name);
	r=kernel_call(n,"LinkFdb",args,&result);
	cJSON_Delete(args);
	if(r){ipcbus_result_release(n->bus,&result);
		return netd_call_error(call,r,"link fdb");}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"entries");ipcbus_write_array_begin(&w);
	for(size_t i=0;i<ipcbus_view_count(result.value);i++){
		ipcbus_view item=ipcbus_view_at(result.value,i);
		const char*address=ipcbus_view_string(ipcbus_view_get(item,
			"address"),NULL);
		const char*port=ipcbus_view_string(ipcbus_view_get(item,"port"),NULL);
		uint8_t mac[6];
		ipcbus_write_map_begin(&w);
		if(!address||net_parse_hardware(address,mac,sizeof(mac))){
			memset(mac,0,sizeof(mac));
		}
		ipcbus_write_key(&w,"mac");ipcbus_write_blob(&w,mac,sizeof(mac));
		if(port){ipcbus_write_key(&w,"port");ipcbus_write_string(&w,port);}
		ipcbus_write_key(&w,"local");ipcbus_write_bool(&w,false);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&encoded,&length);
	if(!r)r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	ipcbus_result_release(n->bus,&result);
	return r;
}

int netd_method_RouteGet(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	netd*n=data;
	const char*address=ipcbus_view_string(ipcbus_view_get(msg->value,
		"address"),NULL);
	const char*link_id=ipcbus_view_string(ipcbus_view_get(msg->value,
		"link"),NULL);
	netd_link*link=link_id?link_arg(n,link_id):NULL;
	ipcbus_result result={0};
	cJSON*args=NULL;
	int r;
	(void)bus;
	if(!address||(link_id&&!link))return netd_call_error(call,EINVAL,
		"route lookup");
	args=cJSON_CreateObject();
	if(!args)return netd_call_error(call,ENOMEM,"route lookup");
	cJSON_AddStringToObject(args,"address",address);
	if(link&&(r=kernel_object(args,link))){cJSON_Delete(args);
		return netd_call_error(call,r,"route lookup");}
	r=kernel_call(n,"RouteGet",args,&result);
	cJSON_Delete(args);
	if(r){ipcbus_result_release(n->bus,&result);
		return netd_call_error(call,r,"route lookup");}
	r=netd_call_view(call,result.value);
	ipcbus_result_release(n->bus,&result);
	return r;
}

int netd_method_SocketSnapshot(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data){
	netd*n=data;
	int64_t family=0;
	bool processes=false;
	const char*protocol=ipcbus_view_string(ipcbus_view_get(msg->value,
		"protocol"),NULL);
	ipcbus_result result={0};
	cJSON*args=NULL;
	int r;
	(void)bus;
	if(ipcbus_view_get(msg->value,"family").at&&
	   (!ipcbus_view_int(ipcbus_view_get(msg->value,"family"),&family)||
	    family<0||family>10))return netd_call_error(call,EINVAL,"sockets");
	if(ipcbus_view_get(msg->value,"processes").at&&
	   !ipcbus_view_bool(ipcbus_view_get(msg->value,"processes"),&processes))
		return netd_call_error(call,EINVAL,"sockets");
	if(processes){
		struct ipcbus_call_subject subject;
		if(!netd_process_viewer(msg)||ipcbus_call_subject_get(call,&subject)<0||!subject.role)
			return netd_call_error(call,EACCES,"process data requires a system administrator");
	}
	args=cJSON_CreateObject();
	if(!args)return netd_call_error(call,ENOMEM,"sockets");
	cJSON_AddNumberToObject(args,"family",(double)family);
	cJSON_AddStringToObject(args,"protocol",protocol?: "all");
	cJSON_AddBoolToObject(args,"processes",processes&&netd_process_viewer(msg));
	cJSON_AddNumberToObject(args,"uid",(double)msg->uid);
	r=kernel_call(n,"Sockets",args,&result);
	cJSON_Delete(args);
	if(r){ipcbus_result_release(n->bus,&result);
		return netd_call_error(call,r,"sockets");}
	r=netd_call_view(call,result.value);
	ipcbus_result_release(n->bus,&result);
	return r;
}

int netd_method_RfkillList(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	netd*n=data;
	ipcbus_result list={0};
	cJSON*reply=NULL,*items;
	int r=0;
	(void)msg;(void)data;
	if(ipcbus_call_method(n->bus,RFKILL_BUS,"ListPage",NULL,&list)<0){
		if(errno!=ENOENT)return netd_call_error(call,errno,"rfkill");
	}else if(list.status<0){
		r=list.status<0?-list.status:list.status;
		ipcbus_result_release(n->bus,&list);
		return netd_call_error(call,r,"rfkill");
	}
	reply=cJSON_CreateObject();
	items=cJSON_CreateArray();
	if(!reply||!items){r=ENOMEM;goto out;}
	cJSON_AddItemToObject(reply,"items",items);
	ipcbus_view entries=ipcbus_view_get(list.value,"entries");
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		const char*path=ipcbus_view_string(ipcbus_view_get(
			ipcbus_view_at(entries,i),"path"),NULL);
		ipcbus_result info={0},soft={0},hard={0},index={0};
		const char*name,*type;
		bool blocked=false,flag=false;
		int64_t id;
		cJSON*item;
		if(!path||ipcbus_read_property(n->bus,path,"Info",&info)<0)
			continue;
		name=ipcbus_view_string(ipcbus_view_get(info.value,"name"),NULL);
		type=ipcbus_view_string(ipcbus_view_get(info.value,"type"),NULL);
		if(!name||!type||ipcbus_read_property(n->bus,path,"Index", &index)<0||
		   !ipcbus_view_int(index.value,&id)){
			ipcbus_result_release(n->bus,&info);
			ipcbus_result_release(n->bus,&index);
			continue;
		}
		(void)ipcbus_read_property(n->bus,path,"SoftBlocked",&soft);
		(void)ipcbus_read_property(n->bus,path,"HardBlocked",&hard);
		(void)ipcbus_view_bool(soft.value,&blocked);
		(void)ipcbus_view_bool(hard.value,&flag);
		item=cJSON_CreateObject();
		if(!item){r=ENOMEM;
			ipcbus_result_release(n->bus,&info);
			ipcbus_result_release(n->bus,&index);
			ipcbus_result_release(n->bus,&soft);
			ipcbus_result_release(n->bus,&hard);
			goto out;
		}
		cJSON_AddNumberToObject(item,"id",(double)id);
		cJSON_AddStringToObject(item,"name",name);
		cJSON_AddStringToObject(item,"type",type);
		cJSON_AddBoolToObject(item,"soft",blocked);
		cJSON_AddBoolToObject(item,"hard",flag);
		cJSON_AddItemToArray(items,item);
		ipcbus_result_release(n->bus,&info);
		ipcbus_result_release(n->bus,&index);
		ipcbus_result_release(n->bus,&soft);
		ipcbus_result_release(n->bus,&hard);
	}
	if(!r)r=netd_call_reply(call,reply);
out:
	ipcbus_result_release(n->bus,&list);
	cJSON_Delete(reply);
	(void)bus;
	return r?netd_call_error(call,r,"rfkill"):0;
}

static int bluetooth_block(netd*n,bool blocked,int64_t id,const char*name){
	ipcbus_result result={0};
	const char*path=NULL;
	int r;
	if(ipcbus_read_property(n->bus,BLUETOOTH_BUS,"State",&result)<0)
		return errno;
	ipcbus_view adapters=ipcbus_view_get(result.value,"Adapters");
	for(size_t i=0;i<ipcbus_view_count(adapters);i++){
		ipcbus_view item=ipcbus_view_at(adapters,i);
		const char*address=ipcbus_view_string(ipcbus_view_get(item,
			"Address"),NULL);
		int64_t adapter_id=0;
		(void)ipcbus_view_int(ipcbus_view_get(item,"Id"),&adapter_id);
		const char*adapter_name=ipcbus_view_string(ipcbus_view_get(item,
			"Name"),NULL);
		if(!address||(adapter_id!=id&&adapter_id!=0&&
		   (!name||!adapter_name||strcmp(name,adapter_name))))continue;
		path=ipcbus_view_string(ipcbus_view_get(item,"Path"),NULL);
		if(path)break;
	}
	if(!path){ipcbus_result_release(n->bus,&result);return ENODEV;}
	{
		cJSON*args=cJSON_CreateObject();
		if(!args){ipcbus_result_release(n->bus,&result);return ENOMEM;}
		cJSON_AddStringToObject(args,"Adapter",path);
		cJSON_AddBoolToObject(args,"Blocked",blocked);
		r=bus_call(n,BLUETOOTH_BUS,"SetBlocked",args,&result);
		cJSON_Delete(args);
	}
	ipcbus_result_release(n->bus,&result);
	return r;
}

int netd_method_SetRfkill(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	netd*n=data;
	ipcbus_result list={0};
	int64_t id;
	bool blocked,found=false;
	char path[256]={0},type[32]={0},name[64]={0};
	int r=ENODEV;
	(void)bus;
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"network administration required");
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"id"),&id)||id<=0||
	   id>UINT_MAX||!ipcbus_view_bool(ipcbus_view_get(msg->value,"blocked"),
		&blocked))return netd_call_error(call,EINVAL,"rfkill");
	if(ipcbus_call_method(n->bus,RFKILL_BUS,"ListPage",NULL,&list)<0)
		return netd_call_error(call,errno,"rfkill");
	if(list.status<0){
		r=list.status<0?-list.status:list.status;
		ipcbus_result_release(n->bus,&list);
		return netd_call_error(call,r,"rfkill");
	}
	ipcbus_view entries=ipcbus_view_get(list.value,"entries");
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		const char*object=ipcbus_view_string(ipcbus_view_get(
			ipcbus_view_at(entries,i),"path"),NULL);
		ipcbus_result info={0},index={0};
		const char*candidate_name,*candidate_type;
		int64_t candidate_id;
		if(!object||ipcbus_read_property(n->bus,object,"Info",&info)<0)
			continue;
		candidate_name=ipcbus_view_string(ipcbus_view_get(info.value,
			"name"),NULL);
		candidate_type=ipcbus_view_string(ipcbus_view_get(info.value,
			"type"),NULL);
		if(!candidate_name||!candidate_type||
		   ipcbus_read_property(n->bus,object,"Index",&index)<0||
		   !ipcbus_view_int(index.value,&candidate_id)||candidate_id!=id){
			ipcbus_result_release(n->bus,&info);
			ipcbus_result_release(n->bus,&index);
			continue;
		}
		strlcpy(path,object,sizeof(path));
		strlcpy(type,candidate_type,sizeof(type));
		strlcpy(name,candidate_name,sizeof(name));
		found=true;
		ipcbus_result_release(n->bus,&info);
		ipcbus_result_release(n->bus,&index);
		break;
	}
	ipcbus_result_release(n->bus,&list);
	if(!found)return netd_call_error(call,ENODEV,"rfkill");
	if(!strcmp(type,"bluetooth")){
		r=bluetooth_block(n,blocked,id,name);
	}else{
		ipcbus_value*value=ipcbus_value_bool(blocked);
		if(!value)return netd_call_error(call,ENOMEM,"rfkill");
		if(ipcbus_write_property(n->bus,path,"SoftBlocked",value)<0)
			r=errno;
		else r=0;
		ipcbus_value_free(value);
	}
	if(r)return netd_call_error(call,r,"rfkill");
	return operation_result(n,call,NULL,NULL,NULL);
}
