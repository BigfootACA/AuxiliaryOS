/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<net/if.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

#ifdef CONFIG_SELFTEST
static bool test_state_write_failures;
static bool test_state_create_failures;

void netd_link_test_fail_state_writes(bool fail){
	test_state_write_failures=fail;
}

void netd_link_test_fail_state_create(bool fail){
	test_state_create_failures=fail;
}
#endif

static int set_property(netd*n,int handle,const cJSON*value){
	ipcbus_writer w;
	int r;
#ifdef CONFIG_SELFTEST
	if(test_state_write_failures){
		errno=EIO;
		return EIO;
	}
#endif
	if(n)return netd_set_property(n,handle,value);
	ipcbus_writer_init(&w,NULL,0);
	r=net_json_write(&w,value);
	if(!r)r=ipcbus_property_set_writer(handle,&w);
	ipcbus_writer_fini(&w);
	return r<0?errno:0;
}

static bool wildcard(const char*pattern,const char*text){
	if(!pattern||!text)return false;
	for(;;){
		if(*pattern=='*'){
			while(*pattern=='*')pattern++;
			if(!*pattern)return true;
			for(;*text;text++)if(wildcard(pattern,text))return true;
			return false;
		}
		if(!*pattern||!*text)return !*pattern&&!*text;
		if(*pattern!=*text)return false;
		pattern++;
		text++;
	}
}

static bool link_matches(cJSON*profile,netd_link*link){
	cJSON*network=cJSON_GetObjectItemCaseSensitive(profile,"network");
	cJSON*match=cJSON_GetObjectItemCaseSensitive(profile,"match");
	const char*interface=net_json_string(network,"interface","");
	const char*kind=match?net_json_string(match,"kind",NULL):NULL;
	const char*mac=match?net_json_string(match,"mac",NULL):NULL;
	const char*type=net_json_string(profile,"type","");
	char hardware[32]="";
	if(!strcmp(link->kind,"wireguard"))return false;
	if(!wildcard(interface,link->name))return false;
	if(!strcmp(type,"wifi")&&strcmp(link->kind,"wifi"))return false;
	if(strcmp(type,"wifi")&&!strcmp(link->kind,"wifi"))return false;
	if(kind&&strcmp(kind,link->kind))return false;
	if(mac){
		net_format_mac(link->hardware,link->hardware_len,hardware,
			sizeof(hardware));
		if(!wildcard(mac,hardware))return false;
	}
	return true;
}

static unsigned match_score(cJSON*profile,netd_link*link){
	cJSON*match=cJSON_GetObjectItemCaseSensitive(profile,"match");
	cJSON*network=cJSON_GetObjectItemCaseSensitive(profile,"network");
	const char*interface=net_json_string(network,"interface","");
	const char*kind=match?net_json_string(match,"kind",NULL):NULL;
	unsigned score=0;
	(void)link;
	if(match&&net_json_string(match,"mac",NULL))score+=4;
	if(strchr(interface,'*'))score+=1;
	if(kind)score+=2;
	return score;
}

static void write_info(ipcbus_writer*w,netd*n,netd_link*link){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"id");ipcbus_write_string(w,link->id);
	ipcbus_write_key(w,"kernel");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ifindex");ipcbus_write_int(w,link->kernel.ifindex);
	ipcbus_write_key(w,"incarnation");ipcbus_write_int(w,link->kernel.incarnation);
	ipcbus_write_map_end(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,link->name);
	ipcbus_write_key(w,"kind");ipcbus_write_string(w,link->kind);
	if(link->usb){
		ipcbus_write_key(w,"transport");
		ipcbus_write_string(w,"usb");
	}
	ipcbus_write_key(w,"hardware");ipcbus_write_blob(w,link->hardware,
		link->hardware_len);
	ipcbus_write_map_end(w);
	(void)n;
}

static cJSON*public_neighbours(const cJSON*source){
	cJSON*empty=NULL;
	cJSON*copy;
	if(!source&&!(empty=cJSON_CreateArray()))return NULL;
	copy=cJSON_Duplicate(source?source:empty,1);
	cJSON_Delete(empty);
	if(!copy)return NULL;
	for(cJSON*item=copy->child;item;item=item->next)
		if(cJSON_IsObject(item))cJSON_DeleteItemFromObjectCaseSensitive(item,"hardware");
	return copy;
}

cJSON*netd_link_state_json(netd*n,netd_link*link){
	cJSON*state=cJSON_CreateObject(),*error;
	if(!state)return NULL;
	cJSON_AddStringToObject(state,"id",link->id);
	cJSON_AddStringToObject(state,"epoch",n->epoch);
	cJSON_AddNumberToObject(state,"generation",(double)n->generation);
	cJSON_AddStringToObject(state,"name",link->name);
	cJSON_AddStringToObject(state,"kind",link->kind);
	if(link->usb)cJSON_AddStringToObject(state,"transport","usb");
	{
		cJSON*kernel=cJSON_CreateObject();
		if(!kernel){cJSON_Delete(state);return NULL;}
		cJSON_AddNumberToObject(kernel,"ifindex",link->kernel.ifindex);
		cJSON_AddNumberToObject(kernel,"incarnation",link->kernel.incarnation);
		cJSON_AddItemToObject(state,"kernel",kernel);
	}
	cJSON_AddBoolToObject(state,"managed",link->managed);
	cJSON_AddBoolToObject(state,"admin_up",link->admin_up);
	cJSON_AddBoolToObject(state,"carrier",link->carrier);
	cJSON_AddNumberToObject(state,"mtu",link->mtu);
	if(link->connection[0])cJSON_AddStringToObject(state,"connection",link->connection);
	cJSON_AddItemToObject(state,"addresses",link->addresses?
		cJSON_Duplicate(link->addresses,1):cJSON_CreateArray());
	cJSON_AddItemToObject(state,"routes",link->routes?
		cJSON_Duplicate(link->routes,1):cJSON_CreateArray());
	{
		cJSON*neighbours=public_neighbours(link->neighbours);
		if(!neighbours){cJSON_Delete(state);return NULL;}
		cJSON_AddItemToObject(state,"neighbours",neighbours);
	}
	cJSON_AddItemToObject(state,"ra_dns",link->ra_dns?
		cJSON_Duplicate(link->ra_dns,1):cJSON_CreateObject());
	{
		cJSON*dns=cJSON_CreateArray(),*record=NULL;
		netd_connection*c=netd_connection_find(n,link->connection);
		if(!dns){cJSON_Delete(state);return NULL;}
		if(c&&(record=netd_connection_dns(n,c)))cJSON_AddItemToArray(dns,record);
		cJSON_AddItemToObject(state,"dns",dns);
	}
	cJSON_AddNumberToObject(state,"rx_bytes",(double)link->rx_bytes);
	cJSON_AddNumberToObject(state,"tx_bytes",(double)link->tx_bytes);
	error=cJSON_CreateObject();
	if(error){
		cJSON_AddNumberToObject(error,"code",0);
		cJSON_AddStringToObject(error,"name","None");
		cJSON_AddStringToObject(error,"message","");
		cJSON_AddItemToObject(state,"last_error",error);
	}
	return state;
}

static int publish_link_state(netd*n,netd_link*link){
	cJSON*state=netd_link_state_json(n,link);
	int r;
	if(!state)return ENOMEM;
	if(link->state_prop<0)r=EBADF;
	else r=set_property(n,link->state_prop,state);
	if(!r&&link->events>=0)
		r=net_bus_publish(link->events,state);
	cJSON_Delete(state);
	return r;
}

/* Info is written once at creation, so a later kind needs it rewritten. */
int netd_link_set_kind(netd*n,netd_link*link,const char*kind){
	char old[sizeof(link->kind)];
	ipcbus_writer w;
	int r=0;
	if(!strcmp(link->kind,kind))
		return 0;
	strlcpy(old,link->kind,sizeof(old));
	strlcpy(link->kind,kind,sizeof(link->kind));
	if(link->info_prop<0)
		return 0;
	ipcbus_writer_init(&w,NULL,0);
	write_info(&w,n,link);
	if(ipcbus_property_set_writer(link->info_prop,&w)<0)
		r=errno;
	ipcbus_writer_fini(&w);
	if(!r)
		r=publish_link_state(n,link);
	/* The old kind makes the next probe try again. */
	if(r)
		strlcpy(link->kind,old,sizeof(link->kind));
	return r;
}

#ifdef CONFIG_SELFTEST
int netd_link_test_publish_state(netd*n,netd_link*link){
	return publish_link_state(n,link);
}
#endif

#define LINK_METHOD(_name) \
static int link_method_##_name(int bus,ipcbus_call*call, \
	const ipcbus_message*msg,void*data){ \
	netd_link*link=data; \
	(void)bus; \
	return netd_link_method(link->netd,link,#_name,call,msg); \
}

LINK_METHOD(SetLink)
LINK_METHOD(Neighbours)
LINK_METHOD(SetNeighbour)
LINK_METHOD(DeleteNeighbour)

static void destroy_link_objects(netd*n,netd_link*link);

int netd_link_create_objects(netd*n,netd_link*link){
	char path[NETD_PATH_MAX];
	ipcbus_writer w;
	int r=0;
	link->netd=n;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Links/%s",link->id);
	ipcbus_writer_init(&w,NULL,0);
	write_info(&w,n,link);
	link->info_prop=ipcbus_create_property_writer(n->bus,path,"Info",
		IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	if(link->info_prop<0)return errno;
	if(ipcbus_chmod(link->info_prop,0444)<0){r=errno;goto fail;}
	#ifdef CONFIG_SELFTEST
	if(test_state_create_failures){
		errno=EIO;
		goto fail;
	}
	#endif
	link->state_prop=ipcbus_create_property(n->bus,path,"State",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(link->state_prop<0){r=errno;goto fail;}
	if(ipcbus_chmod(link->state_prop,0444)<0){r=errno;goto fail;}
	link->events=ipcbus_create_channel(n->bus,path,"Events");
	if(link->events<0){r=errno;goto fail;}
	if(ipcbus_chmod(link->events,0444)<0){r=errno;goto fail;}
	link->set_link=ipcbus_create_method(n->bus,path,"SetLink",
		link_method_SetLink,link);
	link->neighbours_call=ipcbus_create_method(n->bus,path,"Neighbours",
		link_method_Neighbours,link);
	link->set_neighbour=ipcbus_create_method(n->bus,path,"SetNeighbour",
		link_method_SetNeighbour,link);
	link->delete_neighbour=ipcbus_create_method(n->bus,path,"DeleteNeighbour",
		link_method_DeleteNeighbour,link);
	if(link->set_link<0||link->neighbours_call<0||link->set_neighbour<0||
	   link->delete_neighbour<0){r=errno;goto fail;}
	if((r=ipcbus_chmod(link->set_link,0500))||
	   (r=ipcbus_chmod(link->neighbours_call,0555))||
	   (r=ipcbus_chmod(link->set_neighbour,0500))||
	   (r=ipcbus_chmod(link->delete_neighbour,0500))){if(r<0)r=errno;goto fail;}
	if((r=publish_link_state(n,link))){if(r<0)r=errno;goto fail;}
	return 0;
	fail:
	if(r<0)r=errno;
	if(!r)r=EIO;
	destroy_link_objects(n,link);
	return r;
}

static void destroy_link_objects(netd*n,netd_link*link){
	(void)n;
	cJSON_Delete(link->addresses);cJSON_Delete(link->routes);
	cJSON_Delete(link->neighbours);cJSON_Delete(link->ra_dns);
	link->addresses=link->routes=link->neighbours=link->ra_dns=NULL;
	if(link->set_link>=0)close(link->set_link);
	if(link->neighbours_call>=0)close(link->neighbours_call);
	if(link->set_neighbour>=0)close(link->set_neighbour);
	if(link->delete_neighbour>=0)close(link->delete_neighbour);
	if(link->info_prop>=0)close(link->info_prop);
	if(link->state_prop>=0)close(link->state_prop);
	if(link->events>=0)close(link->events);
	link->set_link=link->neighbours_call=link->set_neighbour=-1;
	link->delete_neighbour=link->info_prop=link->state_prop=link->events=-1;
}

static bool is_loopback(const char*name,const char*kind){
	return !strcmp(kind,"loopback")||!strcmp(name,"lo");
}

static int parse_link(netd*n,ipcbus_view value){
	netd_link*old_link;
	ipcbus_view info=ipcbus_view_get(value,"info");
	ipcbus_view kernel=ipcbus_view_get(info,"kernel");
	ipcbus_view state=ipcbus_view_get(value,"state");
	const char*id=ipcbus_view_string(ipcbus_view_get(info,"id"),NULL);
	const char*name=ipcbus_view_string(ipcbus_view_get(info,"name"),NULL);
	const char*kind=ipcbus_view_string(ipcbus_view_get(info,"kind"),NULL);
	const char*transport=ipcbus_view_string(ipcbus_view_get(info,"transport"),NULL);
	const void*hardware;
	cJSON*old_state=NULL,*new_state=NULL;
	size_t hardware_len=0;
	int64_t ifindex,incarnation,mtu=0,rx=0,tx=0;
	bool admin_up=false,carrier=false;
	hardware=ipcbus_view_blob(ipcbus_view_get(info,"hardware"),&hardware_len);
	if(!id||!name||!kind||!ipcbus_view_int(ipcbus_view_get(kernel,"ifindex"),
		&ifindex)||!ipcbus_view_int(ipcbus_view_get(kernel,"incarnation"),
		&incarnation)||ifindex<=0||ifindex>UINT_MAX||incarnation<=0||
	   incarnation>UINT_MAX)return EINVAL;
	netd_link*link=netd_link_find_kernel(n,(unsigned)ifindex,(unsigned)incarnation);
	old_link=netd_link_find(n,id);
	if(old_link!=link){
		netd_connection*old_connection=netd_connection_by_link(n,id);
		if(old_connection)netd_validate_connection_reset(n,old_connection);
	}
	if(!link){
		if(n->nlinks>=ARRAY_SIZE(n->links))return ENOSPC;
		link=&n->links[n->nlinks++];
		memset(link,0,sizeof(*link));
		link->info_prop=link->state_prop=link->events=-1;
		link->set_link=link->neighbours_call=link->set_neighbour=-1;
		link->delete_neighbour=-1;
		link->kernel.ifindex=(unsigned)ifindex;
		link->kernel.incarnation=(unsigned)incarnation;
	}
	if(link->snapshot_was_present)old_state=netd_link_state_json(n,link);
	strlcpy(link->id,id,sizeof(link->id));
	strlcpy(link->name,name,sizeof(link->name));
	strlcpy(link->kind,kind,sizeof(link->kind));
	/* The kernel reports wireless links as ethernet; a known radio keeps them wifi. */
	if(netd_wifi_by_link(n,link->id))
		strlcpy(link->kind,"wifi",sizeof(link->kind));
	link->usb=transport&&!strcmp(transport,"usb");
	link->hardware_len=MIN(hardware_len,sizeof(link->hardware));
	if(hardware)memcpy(link->hardware,hardware,link->hardware_len);
	ipcbus_view_bool(ipcbus_view_get(state,"admin_up"),&admin_up);
	ipcbus_view_bool(ipcbus_view_get(state,"carrier"),&carrier);
	ipcbus_view_int(ipcbus_view_get(state,"mtu"),&mtu);
	ipcbus_view_int(ipcbus_view_get(state,"rx_bytes"),&rx);
	ipcbus_view_int(ipcbus_view_get(state,"tx_bytes"),&tx);
	link->admin_up=admin_up;link->carrier=carrier;
	link->mtu=(unsigned)MAX(mtu,0);
	link->rx_bytes=(uint64_t)MAX(rx,0);link->tx_bytes=(uint64_t)MAX(tx,0);
	cJSON_Delete(link->addresses);cJSON_Delete(link->routes);
	cJSON_Delete(link->neighbours);cJSON_Delete(link->ra_dns);
	link->addresses=link->routes=link->neighbours=link->ra_dns=NULL;
	(void)net_bus_to_json(ipcbus_view_get(value,"addresses"),&link->addresses);
	(void)net_bus_to_json(ipcbus_view_get(value,"routes"),&link->routes);
	(void)net_bus_to_json(ipcbus_view_get(value,"neighbours"),
		&link->neighbours);
	(void)net_bus_to_json(ipcbus_view_get(value,"ra_dns"),&link->ra_dns);
	link->present=true;
	if(is_loopback(name,kind))link->managed=false;
	new_state=netd_link_state_json(n,link);
	link->state_changed=!old_state||!new_state||
		!cJSON_Compare(old_state,new_state,true);
	cJSON_Delete(old_state);
	cJSON_Delete(new_state);
	if(!strcmp(kind,"wireguard"))link->managed=false;
	return 0;
}

#ifdef CONFIG_SELFTEST
int netd_link_test_parse(netd*n,ipcbus_view value){
	return parse_link(n,value);
}
#endif

static void kernel_event(int bus,int sub,const ipcbus_message*msg,void*data){
	netd*n=data;
	(void)bus;
	if(sub!=n->kernel_sub)return;
	switch(msg->type){
	case IPCBUS_MSG_HANGUP:
		n->kernel_sub=-1;
		ipcbus_close(sub);
		break;
	case IPCBUS_MSG_UP:
	case IPCBUS_MSG_EVENT:
	case IPCBUS_MSG_LOST:
		break;
	default:
		return;
	}
	if(!n->resnapshot_deadline)n->resnapshot_deadline=net_now_ms()+50;
}

int netd_subscribe_kernel(netd*n,const char*path){
	if(n->kernel_sub>=0)return 0;
	n->kernel_sub=ipcbus_subscribe(n->bus,path,"Events",kernel_event,n);
	return n->kernel_sub<0?errno:0;
}

int netd_link_refresh_carrier(netd*n,netd_link*link){
	char path[NETD_PATH_MAX];
	ipcbus_result result={0};
	int r=0;
	snprintf(path,sizeof(path),NETD_KERNEL_BUS"/Links/%s",link->id);
	if(ipcbus_read_property(n->bus,path,"State",&result)<0)return errno;
	if(result.status<0)r=-result.status;
	else if(!ipcbus_view_bool(ipcbus_view_get(result.value,"carrier"),
		&link->carrier))r=EINVAL;
	ipcbus_result_release(n->bus,&result);
	return r;
}

int netd_snapshot(netd*n){
	ipcbus_result result={0};
	ipcbus_shm_ref ref;
	ipcbus_view root,links;
	void*map=NULL;
	int r;
	if(ipcbus_call_method(n->bus,NETD_KERNEL_BUS,"Snapshot",NULL,&result)<0)
		return errno;
	if(result.status<0){r=-result.status;goto done;}
	if(!ipcbus_view_shm(ipcbus_view_get(result.value,"data"),&ref)){
		r=ENODATA;goto done;
	}
	if(ipcbus_shm_map(&ref,false,&map)<0){r=errno;goto done;}
	root=ipcbus_view_root(map,ref.size,NULL);
	links=ipcbus_view_get(root,"links");
	for(size_t i=0;i<n->nlinks;i++){
		n->links[i].snapshot_was_present=n->links[i].present;
		n->links[i].present=false;
		n->links[i].state_changed=false;
	}
	for(size_t i=0;i<ipcbus_view_count(links);i++){
		if((r=parse_link(n,ipcbus_view_at(links,i))))goto unmap;
	}
	for(size_t i=0;i<n->nlinks;i++){
		netd_link*link=&n->links[i];
		if(!link->present)continue;
		if(link->info_prop<0)r=netd_link_create_objects(n,link);
		else if(link->state_changed)r=publish_link_state(n,link);
		else r=0;
		if(r)goto unmap;
		link->state_changed=false;
	}
	for(size_t i=0;i<n->nlinks;i++){
		netd_link*link=&n->links[i];
		if(link->present)continue;
		netd_connection*c=netd_connection_by_link(n,link->id);
		if(c)netd_stop_connection(n,c,false,NULL,0);
		destroy_link_objects(n,link);
	}
	r=netd_publish_network(n);
unmap:
	if(map)ipcbus_shm_unmap(&ref,map);
done:
	ipcbus_result_release(n->bus,&result);
	return r;
}

cJSON*netd_profile_for_link(netd*n,netd_link*link){
	netd_profile*best=NULL;
	unsigned best_score=0;
	int64_t best_signal=INT64_MIN;
	if(!link->present||!strcmp(link->kind,"loopback")||
	   !net_json_bool(cJSON_GetObjectItemCaseSensitive(n->config,"policy"),
		"autoconnect",true))return NULL;
	for(size_t i=0;i<n->nprofiles;i++){
		netd_profile*p=&n->profiles[i];
		unsigned score;
		int64_t signal=INT64_MIN;
		if(!p->autoconnect||!link_matches(p->value,link))continue;
		score=match_score(p->value,link);
		if(!strcmp(link->kind,"wifi")){
			netd_wifi*wifi=netd_wifi_by_link(n,link->id);
			if(wifi)signal=netd_wifi_profile_signal(n,wifi,p->value);
		}
		if(!best||p->priority>best->priority||
		   (p->priority==best->priority&&score>best_score)||
		   (p->priority==best->priority&&score==best_score&&
		    signal>best_signal)||
		   (p->priority==best->priority&&score==best_score&&
		    signal==best_signal&&strcmp(p->id,best->id)<0)){
			best=p;best_score=score;best_signal=signal;
		}
	}
	return best?best->value:NULL;
}
