/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

static netd_link*server_link(netd*n,const char*interface){
	netd_link*link;
	if(!interface)return NULL;
	if((link=netd_link_find(n,interface)))return link;
	for(size_t i=0;i<n->nlinks;i++)
		if(n->links[i].present&&!strcmp(n->links[i].name,interface))
			return &n->links[i];
	return NULL;
}

static void write_strings(ipcbus_writer*w,const char*key,const cJSON*array){
	ipcbus_write_key(w,key);ipcbus_write_array_begin(w);
	if(cJSON_IsArray(array))
		for(const cJSON*item=array->child;item;item=item->next)
			if(cJSON_IsString(item))ipcbus_write_string(w,item->valuestring);
	ipcbus_write_array_end(w);
}

static void write_reservations(ipcbus_writer*w,const cJSON*array){
	ipcbus_write_key(w,"reservations");ipcbus_write_array_begin(w);
	if(cJSON_IsArray(array))for(const cJSON*item=array->child;item;
	   item=item->next){
		const char*address=net_json_string(item,"address",NULL);
		const char*mac=net_json_string(item,"mac",NULL);
		const char*client=net_json_string(item,"client_id_hex",NULL);
		const char*hostname=net_json_string(item,"hostname",NULL);
		char*hex=NULL;
		uint8_t hardware[16];
		size_t length=0;
		if(!address)continue;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"address");ipcbus_write_string(w,address);
		if(mac){
			if(net_parse_hardware(mac,hardware,sizeof(hardware))){
				ipcbus_write_map_end(w);
				continue;
			}
			hex=net_hex_encode(hardware,6);
			if(!hex){
				ipcbus_write_map_end(w);
				continue;
			}
			ipcbus_write_key(w,"mac");ipcbus_write_string(w,hex);
			free(hex);
		}else if(client){
			if(net_hex_decode(client,hardware,sizeof(hardware),&length)||
			   length<2||length>255){
				ipcbus_write_map_end(w);
				continue;
			}
			ipcbus_write_key(w,"client_id_hex");
			ipcbus_write_string(w,client);
		}else{
			ipcbus_write_map_end(w);
			continue;
		}
		if(hostname){
			ipcbus_write_key(w,"hostname");
			ipcbus_write_string(w,hostname);
		}
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
}

int netd_dhcp_server_write(netd*n,ipcbus_writer*w){
	const cJSON*servers=cJSON_GetObjectItemCaseSensitive(n->config,
		"dhcp_servers");
	if(!cJSON_IsArray(servers))return 0;
	for(const cJSON*server=servers->child;server;server=server->next){
		const char*id=net_json_string(server,"id",NULL);
		const char*interface=net_json_string(server,"interface",NULL);
		const char*address=net_json_string(server,"address",NULL);
		const char*start=net_json_string(server,"pool_start",NULL);
		const char*end=net_json_string(server,"pool_end",NULL);
		const char*router=net_json_string(server,"router",NULL);
		const char*uplink=net_json_string(server,"uplink",NULL);
		const char*domain=net_json_string(server,"domain",NULL);
		char gateway[INET_ADDRSTRLEN];
		netd_link*link=server_link(n,interface);
		if(!id||!link||!link->present||
		   !net_json_bool(server,"enabled",true))continue;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"id");ipcbus_write_string(w,id);
		ipcbus_write_key(w,"link");ipcbus_write_string(w,link->id);
		ipcbus_write_key(w,"kernel");ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"ifindex");ipcbus_write_int(w,
			link->kernel.ifindex);
		ipcbus_write_key(w,"incarnation");ipcbus_write_int(w,
			link->kernel.incarnation);
		ipcbus_write_map_end(w);
		ipcbus_write_key(w,"address");
		ipcbus_write_string(w,address?:"");
		ipcbus_write_key(w,"pool_start");
		ipcbus_write_string(w,start?:"");
		ipcbus_write_key(w,"pool_end");ipcbus_write_string(w,end?:"");
		ipcbus_write_key(w,"lease_seconds");ipcbus_write_int(w,
			net_json_int(server,"lease_seconds",3600,60,604800));
		ipcbus_write_key(w,"authoritative");ipcbus_write_bool(w,
			net_json_bool(server,"authoritative",false));
		ipcbus_write_key(w,"dns_listen");ipcbus_write_bool(w,
			net_json_bool(server,"dns_listen",false));
		if(uplink&&address){
			const char*slash=strchr(address,'/');
			if(slash&&(size_t)(slash-address)<sizeof(gateway)){
				memcpy(gateway,address,(size_t)(slash-address));
				gateway[slash-address]=0;
				router=gateway;
			}
		}
		if(router&&*router){
			ipcbus_write_key(w,"router");
			ipcbus_write_string(w,router);
		}
		write_strings(w,"dns",cJSON_GetObjectItemCaseSensitive(server,
			"dns"));
		write_strings(w,"ntp",cJSON_GetObjectItemCaseSensitive(server,
			"ntp"));
		if(domain&&*domain){
			ipcbus_write_key(w,"domain");ipcbus_write_string(w,domain);
		}
		if(cJSON_GetObjectItemCaseSensitive(server,"mtu")){
			ipcbus_write_key(w,"mtu");ipcbus_write_int(w,
				net_json_int(server,"mtu",1500,68,65535));
		}
		write_reservations(w,cJSON_GetObjectItemCaseSensitive(server,
			"reservations"));
		ipcbus_write_map_end(w);
	}
	return 0;
}

static cJSON*server_summary(netd*n,const cJSON*server){
	ipcbus_result result={0};
	char path[NETD_PATH_MAX];
	const char*id=net_json_string(server,"id",NULL);
	const char*uplink=net_json_string(server,"uplink",NULL);
	cJSON*state=NULL,*summary,*error;
	if(!id)return NULL;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Dhcp/Servers/%s",id);
	if(n->dhcpd.available&&ipcbus_read_property(n->bus,path,"State",&result)>=0){
		if(result.status>=0)net_bus_to_json(result.value,&state);
		ipcbus_result_release(n->bus,&result);
	}
	if(state){summary=state;goto sharing;}
	if(!(summary=cJSON_CreateObject()))return NULL;
	cJSON_AddStringToObject(summary,"id",id);
	cJSON_AddStringToObject(summary,"link",
		net_json_string(server,"interface",""));
	cJSON_AddBoolToObject(summary,"running",false);
	cJSON_AddStringToObject(summary,"pool_start",
		net_json_string(server,"pool_start",""));
	cJSON_AddStringToObject(summary,"pool_end",
		net_json_string(server,"pool_end",""));
	cJSON_AddNumberToObject(summary,"active",0);
	cJSON_AddNumberToObject(summary,"offered",0);
	cJSON_AddNumberToObject(summary,"declined",0);
	if((error=cJSON_CreateObject())){
		cJSON_AddNumberToObject(error,"code",0);
		cJSON_AddStringToObject(error,"name","None");
		cJSON_AddStringToObject(error,"message","");
		cJSON_AddItemToObject(summary,"last_error",error);
	}
sharing:
	if(uplink){
		cJSON_AddStringToObject(summary,"uplink",uplink);
		cJSON_AddBoolToObject(summary,"tether_active",!strcmp(n->tether_id,id));
		cJSON_AddNumberToObject(summary,"tether_error",
			net_json_bool(server,"enabled",true)?n->tether_error:0);
	}
	return summary;
}

cJSON*netd_dhcp_servers_json(netd*n){
	const cJSON*servers=cJSON_GetObjectItemCaseSensitive(n->config,
		"dhcp_servers");
	cJSON*array=cJSON_CreateArray();
	if(!array)return NULL;
	if(cJSON_IsArray(servers))for(const cJSON*item=servers->child;item;
	   item=item->next){
		cJSON*state=server_summary(n,item);
		if(state)cJSON_AddItemToArray(array,state);
	}
	return array;
}

static int update_servers(netd*n,const cJSON*input,const char*disable,
	int expected,char*error,size_t size){
	cJSON*copy=cJSON_Duplicate(n->config,1),*servers,*revision,*item=NULL;
	int r;
	if(!copy)return ENOMEM;
	if((uint64_t)expected!=n->config_revision){
		cJSON_Delete(copy);
		snprintf(error,size,"stale revision");
		return ESTALE;
	}
	servers=cJSON_GetObjectItemCaseSensitive(copy,"dhcp_servers");
	if(!cJSON_IsArray(servers)){
		cJSON_Delete(copy);
		snprintf(error,size,"invalid dhcp servers");
		return EINVAL;
	}
	if(disable){
		for(item=servers->child;item;item=item->next)
			if(!strcmp(net_json_string(item,"id",""),disable))break;
		if(!item){
			cJSON_Delete(copy);
			snprintf(error,size,"dhcp server not found");
			return ENOENT;
		}
		cJSON_ReplaceItemInObjectCaseSensitive(item,"enabled",
			cJSON_CreateBool(false));
	}else{
		const char*id=net_json_string(input,"id",NULL);
		cJSON*replacement;
		if(!id||!cJSON_IsObject(input)){
			cJSON_Delete(copy);
			snprintf(error,size,"invalid dhcp server");
			return EINVAL;
		}
		for(item=servers->child;item;item=item->next)
			if(!strcmp(net_json_string(item,"id",""),id))break;
		replacement=cJSON_Duplicate(input,1);
		if(!replacement){
			cJSON_Delete(copy);
			return ENOMEM;
		}
		cJSON_ReplaceItemInObjectCaseSensitive(replacement,"enabled",
			cJSON_CreateBool(net_json_bool(input,"enabled",true)));
		if(item)cJSON_ReplaceItemViaPointer(servers,item,replacement);
		else cJSON_AddItemToArray(servers,replacement);
	}
	revision=cJSON_GetObjectItemCaseSensitive(copy,"revision");
	if(!revision){
		cJSON_Delete(copy);
		return EINVAL;
	}
	cJSON_SetNumberValue(revision,(double)(n->config_revision+1));
	r=netd_config_commit(n,copy,true,error,size);
	if(!r){
		netd_profiles_reload(n);
		netd_reconcile(n);
		if(n->dhcpd.ready)
			netd_dhcp_configure(n);
		netd_tether_reconcile(n);
	}
	return r;
}

int netd_dhcp_configure_server(netd*n,const cJSON*value,int expected,
	char*error,size_t size){
	return update_servers(n,value,NULL,expected,error,size);
}

int netd_dhcp_disable_server(netd*n,const char*id,int expected,char*error,
	size_t size){
	return update_servers(n,NULL,id,expected,error,size);
}
