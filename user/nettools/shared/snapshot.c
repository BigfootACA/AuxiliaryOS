/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<sys/mman.h>
#include<ipcbus-value.h>
#include"network.h"

int net_tool_snapshot(int bus,cJSON**out){
	ipcbus_result result={0};
	ipcbus_shm_ref ref;
	void*map=NULL;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if(ipcbus_call_method(bus,NETD_BUS_PATH,"Snapshot",NULL,&result)<0)
		return errno;
	if(result.status<0){r=-result.status;goto done;}
	if(!ipcbus_view_shm(ipcbus_view_get(result.value,"data"),&ref)){
		r=ENODATA;goto done;
	}
	if(ipcbus_shm_map(&ref,false,&map)<0){r=errno;goto done;}
	r=net_bus_to_json(ipcbus_view_root(map,ref.size,NULL),out);
	ipcbus_shm_unmap(&ref,map);
done:
	ipcbus_result_release(bus,&result);
	return r;
}

cJSON*net_snapshot_link(cJSON*root,const char*name){
	cJSON*links=cJSON_GetObjectItemCaseSensitive(root,"links");
	if(!cJSON_IsArray(links)||!name)return NULL;
	for(cJSON*link=links->child;link;link=link->next)
		if(!strcmp(net_json_string(link,"name",""),name)||
		   !strcmp(net_json_string(link,"id",""),name))return link;
	return NULL;
}

int net_tool_find_link(int bus,const char*name,cJSON**root,cJSON**link){
	int r;
	if(!name||!root||!link)return EINVAL;
	if((r=net_tool_snapshot(bus,root)))return r;
	if(!(*link=net_snapshot_link(*root,name))){cJSON_Delete(*root);*root=NULL;
		return ENODEV;}
	return 0;
}

int net_tool_edit(int bus,cJSON*arguments,cJSON**result){
	ipcbus_result answer={0};
	ipcbus_value*value=NULL;
	int r;
	if(!cJSON_IsObject(arguments))return EINVAL;
	if((r=net_json_to_bus(arguments,&value)))return r;
	if(ipcbus_call_method(bus,NETD_BUS_PATH,"EditLink",value,&answer)<0)
		r=errno;
	else if(answer.status<0)r=-answer.status;
	else if(result&&net_bus_to_json(answer.value,result))r=ENOMEM;
	ipcbus_value_free(value);
	ipcbus_result_release(bus,&answer);
	return r;
}

cJSON*net_link_addresses(cJSON*link){
	cJSON*value=cJSON_GetObjectItemCaseSensitive(link,"addresses");
	return cJSON_IsArray(value)?value:NULL;
}

cJSON*net_link_routes(cJSON*link){
	cJSON*value=cJSON_GetObjectItemCaseSensitive(link,"routes");
	return cJSON_IsArray(value)?value:NULL;
}

cJSON*net_link_address_specs(cJSON*link){
	cJSON*out=cJSON_CreateArray(),*addresses=net_link_addresses(link);
	if(!out)return NULL;
	for(cJSON*item=addresses?addresses->child:NULL;item;item=item->next){
		cJSON*spec=cJSON_CreateObject();
		if(!spec||!cJSON_AddNumberToObject(spec,"family",
			net_json_int(item,"family",0,0,6))||
		   !cJSON_AddStringToObject(spec,"address",
			net_json_string(item,"address",""))||
		   !cJSON_AddNumberToObject(spec,"prefix",
			net_json_int(item,"prefix",0,0,128))){
			cJSON_Delete(spec);cJSON_Delete(out);return NULL;
		}
		if(cJSON_GetObjectItemCaseSensitive(item,"valid_until_ms"))
			cJSON_AddNumberToObject(spec,"valid_until_ms",
				(double)net_json_i64(item,"valid_until_ms",0,0,INT64_MAX));
		cJSON_AddItemToArray(out,spec);
	}
	return out;
}

cJSON*net_link_route_specs(cJSON*link){
	cJSON*out=cJSON_CreateArray(),*routes=net_link_routes(link);
	if(!out)return NULL;
	for(cJSON*item=routes?routes->child:NULL;item;item=item->next){
		cJSON*spec=cJSON_CreateObject();
		const char*destination=net_json_string(item,"destination",NULL);
		const char*gateway=net_json_string(item,"gateway",NULL);
		if(!spec||!destination||!cJSON_AddNumberToObject(spec,"family",
			net_json_int(item,"family",0,0,6))||
		   !cJSON_AddStringToObject(spec,"destination",destination)||
		   !cJSON_AddNumberToObject(spec,"metric",
			net_json_int(item,"metric",0,0,32766))){
			cJSON_Delete(spec);cJSON_Delete(out);return NULL;
		}
		if(gateway)cJSON_AddStringToObject(spec,"gateway",gateway);
		if(cJSON_GetObjectItemCaseSensitive(item,"valid_until_ms"))
			cJSON_AddNumberToObject(spec,"valid_until_ms",
				(double)net_json_i64(item,"valid_until_ms",0,0,INT64_MAX));
		cJSON_AddItemToArray(out,spec);
	}
	return out;
}

cJSON*net_link_edit_args(cJSON*link){
	cJSON*args=cJSON_CreateObject();
	cJSON*addresses,*routes;
	if(!args)return NULL;
	if(!cJSON_AddStringToObject(args,"link",net_json_string(link,"id",""))||
	   !(addresses=net_link_address_specs(link))||
	   !(routes=net_link_route_specs(link))){
		cJSON_Delete(args);return NULL;
	}
	cJSON_AddItemToObject(args,"addresses",addresses);
	cJSON_AddItemToObject(args,"routes",routes);
	cJSON_AddBoolToObject(args,"up",net_json_bool(link,"admin_up",false));
	cJSON_AddNumberToObject(args,"mtu",net_json_int(link,"mtu",1500,68,65535));
	return args;
}
