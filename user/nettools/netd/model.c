/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

int netd_set_property(netd*n,int handle,const cJSON*value){
	ipcbus_writer w;
	netd_property_cache*cache=NULL;
	uint64_t hash;
	int r;
	if(!n||handle<0||!value)return EINVAL;
	hash=netd_json_hash(value);
	for(size_t i=0;i<ARRAY_SIZE(n->property_cache);i++)
		if(n->property_cache[i].valid&&n->property_cache[i].handle==handle){
			cache=&n->property_cache[i];
			break;
		}
	if(cache&&cache->hash==hash)return 0;
	if(!cache)
		for(size_t i=0;i<ARRAY_SIZE(n->property_cache);i++)
			if(!n->property_cache[i].valid){
				cache=&n->property_cache[i];
				break;
			}
	if(!cache)cache=&n->property_cache[(unsigned)handle%ARRAY_SIZE(n->property_cache)];
	ipcbus_writer_init(&w,NULL,0);
	r=net_json_write(&w,value);
	if(!r)r=ipcbus_property_set_writer(handle,&w);
	ipcbus_writer_fini(&w);
	if(!r){
		cache->handle=handle;
		cache->hash=hash;
		cache->valid=true;
	}
	return r<0?errno:0;
}

static int set_property(netd*n,int handle,const cJSON*value){
	return netd_set_property(n,handle,value);
}

static cJSON*error_json(const char*message){
	cJSON*error=cJSON_CreateObject();
	if(!error)return NULL;
	cJSON_AddNumberToObject(error,"code",message&&*message?EIO:0);
	cJSON_AddStringToObject(error,"name",message&&*message?"Failed":"None");
	cJSON_AddStringToObject(error,"message",message?: "");
	return error;
}

static int publish_collection(netd*n,int property,int channel,const cJSON*items){
	cJSON*value=cJSON_CreateObject();
	int r;
	if(!value)return ENOMEM;
	cJSON_AddItemToObject(value,"Items",cJSON_Duplicate(items,1));
	/* Collection properties are cached like individual state properties. */
	(void)channel;
	r=set_property(n,property,value);
	cJSON_Delete(value);
	return r;
}

void netd_generation(netd*n){
	cJSON*value;
	n->generation++;
	if(!n->generation)n->generation=1;
	if(n->generation_prop>=0&&(value=cJSON_CreateNumber((double)n->generation))){
		set_property(n,n->generation_prop,value);
		cJSON_Delete(value);
	}
}

void netd_event(netd*n,const char*kind,const char*path,
	const char*operation,const char*error){
	cJSON*event=cJSON_CreateObject();
	if(!event)return;
	cJSON_AddStringToObject(event,"epoch",n->epoch);
	cJSON_AddNumberToObject(event,"generation",(double)n->generation);
	cJSON_AddStringToObject(event,"kind",kind);
	cJSON_AddStringToObject(event,"path",path?: "");
	if(operation)cJSON_AddStringToObject(event,"operation",operation);
	if(error)cJSON_AddItemToObject(event,"error",error_json(error));
	if(n->root_events>=0)net_bus_publish(n->root_events,event);
	cJSON_Delete(event);
}

cJSON*netd_root_state_json(netd*n){
	cJSON*state=cJSON_CreateObject(),*error;
	const char*status=n->stop?"stopping":n->ready?(n->degraded?"degraded":"ready"):
		"starting";
	const char*default4=NULL,*default6=NULL;
	bool validated4=false,captive=false;
	if(!state)return NULL;
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		if(strcmp(c->state,"connected"))continue;
		if(c->default4){
			default4=c->id;
			validated4=!strcmp(c->validation,"validated");
		}
		if(c->default6)default6=c->id;
		if(c->default4&&!strcmp(c->validation,"captive"))captive=true;
	}
	cJSON_AddStringToObject(state,"state",status);
	cJSON_AddBoolToObject(state,"online4",n->online4);
	cJSON_AddBoolToObject(state,"online6",n->online6);
	cJSON_AddBoolToObject(state,"validated4",validated4);
	cJSON_AddBoolToObject(state,"validated6",false);
	cJSON_AddBoolToObject(state,"captive",captive);
	if(default4)cJSON_AddStringToObject(state,"default4",default4);
	if(default6)cJSON_AddStringToObject(state,"default6",default6);
	cJSON_AddBoolToObject(state,"dns_ready",n->dns_ready);
	cJSON_AddBoolToObject(state,"airplane",net_json_bool(
		cJSON_GetObjectItemCaseSensitive(n->config,"policy"),"airplane",false));
	cJSON_AddNumberToObject(state,"config_revision",(double)n->config_revision);
	error=error_json(n->last_error);
	if(error)cJSON_AddItemToObject(state,"last_error",error);
	return state;
}

int netd_publish_state(netd*n){
	cJSON*state=netd_root_state_json(n);
	if(!state)return ENOMEM;
	if(n->state_prop>=0)set_property(n,n->state_prop,state);
	cJSON_Delete(state);
	return 0;
}

int netd_publish_links(netd*n){
	cJSON*items=cJSON_CreateArray();
	int r;
	if(!items)return ENOMEM;
	for(size_t i=0;i<n->nlinks;i++)if(n->links[i].present){
		cJSON*item=cJSON_CreateObject();
		if(!item)continue;
		cJSON_AddStringToObject(item,"id",n->links[i].id);
		cJSON*kernel=cJSON_CreateObject();
		if(!kernel){
			cJSON_Delete(item);
			continue;
		}
		cJSON_AddNumberToObject(kernel,"ifindex",n->links[i].kernel.ifindex);
		cJSON_AddNumberToObject(kernel,"incarnation",
			n->links[i].kernel.incarnation);
		cJSON_AddItemToObject(item,"kernel",kernel);
		cJSON_AddStringToObject(item,"name",n->links[i].name);
		cJSON_AddItemToArray(items,item);
	}
	r=publish_collection(n,n->links_items,n->links_events,items);
	cJSON_Delete(items);
	return r;
}

cJSON*netd_profile_summary_json(netd*n,netd_profile*p){
	cJSON*summary=cJSON_CreateObject(),*active=cJSON_CreateArray();
	if(!summary||!active){
		cJSON_Delete(summary);
		cJSON_Delete(active);
		return NULL;
	}
	for(size_t i=0;i<n->nconnections;i++)
		if(!strcmp(n->connections[i].profile,p->id)&&
		   strcmp(n->connections[i].state,"disconnected"))
			cJSON_AddItemToArray(active,cJSON_CreateString(n->connections[i].id));
	cJSON_AddStringToObject(summary,"id",p->id);
	cJSON_AddStringToObject(summary,"name",p->name);
	cJSON_AddStringToObject(summary,"type",p->type);
	cJSON_AddBoolToObject(summary,"autoconnect",p->autoconnect);
	cJSON_AddNumberToObject(summary,"priority",p->priority);
	cJSON_AddStringToObject(summary,"match",
		net_json_string(cJSON_GetObjectItemCaseSensitive(p->value,"match"),
			"kind",""));
	cJSON_AddBoolToObject(summary,"has_secret",
		!strcmp(p->type,"wifi")&&netd_secret_exists(n,p->id));
	cJSON_AddItemToObject(summary,"active",active);
	return summary;
}

int netd_publish_profiles(netd*n){
	cJSON*items=cJSON_CreateArray();
	int r;
	if(!items)return ENOMEM;
	for(size_t i=0;i<n->nprofiles;i++){
		cJSON*summary=netd_profile_summary_json(n,&n->profiles[i]);
		if(summary){
			if(n->profiles[i].summary_prop>=0)
				set_property(n,n->profiles[i].summary_prop,summary);
			cJSON_AddItemToArray(items,summary);
		}
	}
	r=publish_collection(n,n->profiles_items,n->profiles_events,items);
	cJSON_Delete(items);
	return r;
}

static cJSON*connection_addresses(netd*n,netd_connection*c){
	cJSON*array=cJSON_CreateArray();
	if(array&&c->kernel_applied){
		netd_link*link=netd_link_find(n,c->link);
		if(link&&link->addresses)
			cJSON_Delete(array),array=cJSON_Duplicate(link->addresses,1);
	}
	return array?:cJSON_CreateArray();
}

cJSON*netd_connection_state_json(netd*n,netd_connection*c){
		cJSON*state=cJSON_CreateObject(),*dns;
		if(!state)return NULL;
		cJSON_AddStringToObject(state,"id",c->id);
		cJSON_AddStringToObject(state,"epoch",n->epoch);
		cJSON_AddNumberToObject(state,"generation",(double)n->generation);
		cJSON_AddStringToObject(state,"profile",c->profile);
		cJSON_AddStringToObject(state,"link",c->link);
		cJSON_AddStringToObject(state,"state",c->state);
		cJSON_AddStringToObject(state,"stage",c->stage);
		cJSON_AddStringToObject(state,"reason",c->reason);
		cJSON_AddItemToObject(state,"addresses",connection_addresses(n,c));
		netd_link*link=netd_link_find(n,c->link);
		cJSON_AddItemToObject(state,"routes",link&&link->routes?
			cJSON_Duplicate(link->routes,1):cJSON_CreateArray());
		dns=cJSON_CreateArray();
		if(!dns||!cJSON_AddItemToArray(dns,netd_connection_dns(n,c))){
			cJSON_Delete(dns);
			cJSON_Delete(state);
			return NULL;
		}
		cJSON_AddItemToObject(state,"dns",dns);
		cJSON_AddBoolToObject(state,"default4",c->default4);
		cJSON_AddBoolToObject(state,"default6",c->default6);
		cJSON_AddNumberToObject(state,"started_ms",(double)c->started_ms);
		cJSON_AddStringToObject(state,"validation",
			c->validation[0]?c->validation:"unvalidated");
		if(c->validated_ms)
			cJSON_AddNumberToObject(state,"validated_ms",
				(double)c->validated_ms);
		cJSON_AddItemToObject(state,"last_error",error_json(c->last_error));
	return state;
}

int netd_publish_connections(netd*n){
	cJSON*items=cJSON_CreateArray();
	int r;
	if(!items)return ENOMEM;
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		cJSON*state=netd_connection_state_json(n,c);
		if(!state)continue;
		if(c->state_prop>=0)set_property(n,c->state_prop,state);
		cJSON*summary=cJSON_CreateObject();
		if(summary){
			cJSON_AddStringToObject(summary,"id",c->id);
			cJSON_AddStringToObject(summary,"profile",c->profile);
			cJSON_AddStringToObject(summary,"link",c->link);
			cJSON_AddStringToObject(summary,"state",c->state);
			cJSON_AddItemToArray(items,summary);
		}
		cJSON_Delete(state);
	}
	r=publish_collection(n,n->connections_items,n->connections_events,items);
	cJSON_Delete(items);
	return r;
}

int netd_publish_network(netd*n){
	if(netd_route_policy(n)&&!n->last_error[0])
		strlcpy(n->last_error,"DNS configuration failed",
			sizeof(n->last_error));
	(void)netd_publish_connections(n);
	(void)netd_publish_state(n);
	(void)netd_publish_links(n);
	return 0;
}

netd_link*netd_link_find(netd*n,const char*id){
	if(!id)return NULL;
	for(size_t i=0;i<n->nlinks;i++)if(!strcmp(n->links[i].id,id))return &n->links[i];
	return NULL;
}

netd_link*netd_link_resolve(netd*n,const char*id_or_name){
	netd_link*link;
	if(!n||!id_or_name||!*id_or_name)return NULL;
	if((link=netd_link_find(n,id_or_name))&&link->present)return link;
	for(size_t i=0;i<n->nlinks;i++)
		if(n->links[i].present&&!strcmp(n->links[i].name,id_or_name))
			return &n->links[i];
	return NULL;
}

netd_link*netd_link_find_kernel(netd*n,unsigned ifindex,unsigned incarnation){
	for(size_t i=0;i<n->nlinks;i++)
		if(n->links[i].kernel.ifindex==ifindex&&
		   n->links[i].kernel.incarnation==incarnation)return &n->links[i];
	return NULL;
}

netd_profile*netd_profile_find(netd*n,const char*id){
	if(!id)return NULL;
	for(size_t i=0;i<n->nprofiles;i++)if(!strcmp(n->profiles[i].id,id))return &n->profiles[i];
	return NULL;
}

netd_connection*netd_connection_find(netd*n,const char*id){
	if(!id)return NULL;
	for(size_t i=0;i<n->nconnections;i++)if(!strcmp(n->connections[i].id,id))return &n->connections[i];
	return NULL;
}

netd_connection*netd_connection_by_link(netd*n,const char*link){
	if(!link)return NULL;
	for(size_t i=0;i<n->nconnections;i++)if(!strcmp(n->connections[i].link,link)&&
		strcmp(n->connections[i].state,"disconnected"))return &n->connections[i];
	return NULL;
}
