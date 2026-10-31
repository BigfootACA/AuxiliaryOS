/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

static int call_link_direct(netd*n,netd_link*link,const char*name,
	ipcbus_writer*w);

static const char*view_string(ipcbus_view view,const char*key){
	return ipcbus_view_string(ipcbus_view_get(view,key),NULL);
}

static bool view_bool(ipcbus_view view,const char*key,bool fallback){
	bool value;
	return ipcbus_view_bool(ipcbus_view_get(view,key),&value)?value:fallback;
}

static int64_t view_int(ipcbus_view view,const char*key,int64_t fallback){
	int64_t value;
	return ipcbus_view_int(ipcbus_view_get(view,key),&value)?value:fallback;
}

int netd_call_reply(ipcbus_call*call,const cJSON*value){
	ipcbus_writer w;cJSON*empty=NULL;
	int r;
	if(!value&&!(value=empty=cJSON_CreateObject()))return -ENOMEM;
	ipcbus_writer_init(&w,NULL,0);
	r=net_json_write(&w,value);
	if(!r)r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	cJSON_Delete(empty);
	return r<0?-errno:r;
}

int netd_call_view(ipcbus_call*call,ipcbus_view value){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_view(&w,value);
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return r;
}

int netd_call_error(ipcbus_call*call,int error,const char*message){
	char name[128];
	snprintf(name,sizeof(name),"org.auxiliary.Network.Error.%s",
		net_error_name(error));
	return ipcbus_reply_error(call,-error,name,message);
}

bool netd_admin(const ipcbus_message*msg){
	return msg&&msg->uid==0;
}

static int create_method(netd*n,const char*path,const char*name,
	ipcbus_method_cb callback,mode_t mode){
	int r=ipcbus_create_method(n->bus,path,name,callback,n);
	if(r<0)return errno;
	if(ipcbus_chmod(r,mode)<0)return errno;
	return 0;
}

static int create_channel(netd*n,const char*path,const char*name,mode_t mode){
	int r=ipcbus_create_channel(n->bus,path,name);
	if(r<0)return errno;
	if(ipcbus_chmod(r,mode)<0)return errno;
	return r;
}

static int create_collection(netd*n,const char*name,int*items,int*events){
	char path[NETD_PATH_MAX];
	cJSON*empty=cJSON_CreateArray();
	ipcbus_writer w;
	int r;
	if(!empty)return ENOMEM;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/%s",name);
	ipcbus_writer_init(&w,NULL,0);
	net_json_write(&w,empty);
	*items=ipcbus_create_property_writer(n->bus,path,"Items",
		IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	cJSON_Delete(empty);
	if(*items<0)return errno;
	if(ipcbus_chmod(*items,0444)<0)return errno;
	if(events){
		if((*events=ipcbus_create_channel(n->bus,path,"Events"))<0)return errno;
		if(ipcbus_chmod(*events,0444)<0)return errno;
	}
	r=0;
	return r;
}

static cJSON*root_snapshot(netd*n){
	cJSON*root=cJSON_CreateObject(),*array,*state,*dns,*dhcp,*clients,*error;
	if(!root)return NULL;
	cJSON_AddStringToObject(root,"epoch",n->epoch);
	cJSON_AddNumberToObject(root,"generation",(double)n->generation);
	if(!(state=netd_root_state_json(n)))goto fail;
	if(!cJSON_AddItemToObject(root,"root",state)){cJSON_Delete(state);goto fail;}
	if(!(array=cJSON_CreateArray())||!cJSON_AddItemToObject(root,"links",array)){
		cJSON_Delete(array);goto fail;
	}
	for(size_t i=0;i<n->nlinks;i++)if(n->links[i].present){
		cJSON*link=netd_link_state_json(n,&n->links[i]);
		if(!link)continue;
		cJSON_AddItemToArray(array,link);
	}
	if(!(array=cJSON_CreateArray())||!cJSON_AddItemToObject(root,"connections",
		array)){cJSON_Delete(array);goto fail;}
	for(size_t i=0;i<n->nconnections;i++){
		cJSON*item=netd_connection_state_json(n,&n->connections[i]);
		if(!item)continue;
		cJSON_AddItemToArray(array,item);
	}
	if(!(array=cJSON_CreateArray())||!cJSON_AddItemToObject(root,"profiles",
		array)){cJSON_Delete(array);goto fail;}
	for(size_t i=0;i<n->nprofiles;i++){
		cJSON*item=netd_profile_summary_json(n,&n->profiles[i]);
		if(!item)continue;
		cJSON_AddItemToArray(array,item);
	}
	if(!(array=cJSON_CreateArray())||!cJSON_AddItemToObject(root,"radios",array)){
		cJSON_Delete(array);goto fail;
	}
	for(size_t i=0;i<n->nwifi;i++)if(n->wifi[i].present){
		cJSON*item=netd_wifi_state_json(n,&n->wifi[i]);
		if(item)cJSON_AddItemToArray(array,item);
	}
	if(!(array=cJSON_CreateArray())||!cJSON_AddItemToObject(root,"modems",array)){
		cJSON_Delete(array);goto fail;
	}
	if(!(dns=cJSON_CreateObject()))goto fail;
	{
		netd_child*child=&n->children[NETD_CHILD_DNSD];
		const char*state=!child->pid?"unavailable":
			!strcmp(child->state,"ready")?"ready":"starting";
		cJSON*links=cJSON_CreateArray(),*listeners=cJSON_CreateArray();
		cJSON*search=cJSON_CreateArray();
		if(!links||!listeners||!search){
			cJSON_Delete(links);cJSON_Delete(listeners);
			cJSON_Delete(search);cJSON_Delete(dns);goto fail;
		}
		cJSON_AddStringToObject(dns,"state",state);
		cJSON_AddNumberToObject(dns,"config_generation",
			(double)n->generation);
		for(size_t i=0;i<n->nconnections;i++){
			cJSON*item;
			if(strcmp(n->connections[i].state,"connected"))continue;
			item=netd_connection_dns(n,&n->connections[i]);
			if(item)cJSON_AddItemToArray(links,item);
		}
		cJSON_AddItemToObject(dns,"links",links);
		{
			cJSON*item=cJSON_CreateObject();
			if(item){
				cJSON_AddStringToObject(item,"address","127.0.0.1");
				cJSON_AddNumberToObject(item,"port",53);
				cJSON_AddItemToArray(listeners,item);
			}
		}
		cJSON_AddItemToObject(dns,"listeners",listeners);
		cJSON_AddItemToObject(dns,"search",search);
		cJSON_AddNumberToObject(dns,"cache_entries",0);
		cJSON_AddNumberToObject(dns,"cache_bytes",0);
		cJSON_AddNumberToObject(dns,"hits",0);
		cJSON_AddNumberToObject(dns,"misses",0);
		if((error=cJSON_CreateObject())){
			cJSON_AddNumberToObject(error,"code",
				child->last_error[0]?EIO:0);
			cJSON_AddStringToObject(error,"name",
				child->last_error[0]?"Failed":"None");
			cJSON_AddStringToObject(error,"message",child->last_error);
			cJSON_AddItemToObject(dns,"last_error",error);
		}
	}
	if(!cJSON_AddItemToObject(root,"dns",dns)){cJSON_Delete(dns);goto fail;}
	if(!(dhcp=cJSON_CreateObject()))goto fail;
	if(!cJSON_AddItemToObject(root,"dhcp",dhcp)){cJSON_Delete(dhcp);goto fail;}
	cJSON_AddBoolToObject(dhcp,"ready",!strcmp(n->children[NETD_CHILD_DHCPD].state,"ready"));
	if(!(clients=cJSON_CreateArray()))goto fail;
	for(size_t i=0;i<n->nconnections;i++)
		if(n->connections[i].dhcp_started)
			cJSON_AddItemToArray(clients,cJSON_CreateString(
				n->connections[i].link));
	cJSON_AddItemToObject(dhcp,"clients",clients);
	cJSON_AddItemToObject(dhcp,"servers",netd_dhcp_servers_json(n));
	if(!(error=cJSON_CreateObject()))goto fail;
	cJSON_AddNumberToObject(error,"code",n->children[NETD_CHILD_DHCPD].last_error[0]?EIO:0);
	cJSON_AddStringToObject(error,"name",n->children[NETD_CHILD_DHCPD].last_error[0]?"Failed":"None");
	cJSON_AddStringToObject(error,"message",n->children[NETD_CHILD_DHCPD].last_error);
	cJSON_AddItemToObject(dhcp,"last_error",error);
	return root;
fail:
	cJSON_Delete(root);
	return NULL;
}

int netd_method_snapshot(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	netd*n=data;
	cJSON*value;
	ipcbus_writer snapshot;
	ipcbus_writer payload;
	const void*encoded;
	size_t size=0;
	int fd=-1,r;
	void*map=NULL;
	(void)bus;
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"root required");
	value=root_snapshot(n);
	if(!value)return netd_call_error(call,ENOMEM,"snapshot");
	ipcbus_writer_init(&snapshot,NULL,0);
	if(net_json_write(&snapshot,value)||
	   ipcbus_writer_finish(&snapshot,&encoded,&size)){
		ipcbus_writer_fini(&snapshot);
		cJSON_Delete(value);
		return netd_call_error(call,ENOMEM,"snapshot");
	}
	cJSON_Delete(value);
	if((fd=ipcbus_shm_create("netd-snapshot",size,&map))<0){
		ipcbus_writer_fini(&snapshot);
		return netd_call_error(call,errno,"snapshot shm");
	}
	memcpy(map,encoded,size);
	ipcbus_writer_fini(&snapshot);
	munmap(map,size);
	ipcbus_writer_init(&payload,NULL,0);
	ipcbus_write_map_begin(&payload);
	ipcbus_write_key(&payload,"epoch");ipcbus_write_string(&payload,n->epoch);
	ipcbus_write_key(&payload,"generation");
	ipcbus_write_int(&payload,n->generation);
	ipcbus_write_key(&payload,"data");
	ipcbus_write_shm(&payload,fd,0,size,false);
	ipcbus_write_key(&payload,"size");ipcbus_write_int(&payload,size);
	ipcbus_write_key(&payload,"version");ipcbus_write_int(&payload,1);
	ipcbus_write_map_end(&payload);
	r=ipcbus_reply_writer(call,0,&payload);
	ipcbus_writer_fini(&payload);
	close(fd);
	return r<0?-errno:r;
}

static int root_connect(netd*n,ipcbus_call*call,const ipcbus_message*msg){
	ipcbus_view request=msg->value;
	const char*profile_id=view_string(request,"profile");
	const char*link_id=view_string(request,"link");
	netd_profile*profile=netd_profile_find(n,profile_id);
	netd_link*link=link_id?netd_link_find(n,link_id):NULL;
	unsigned owner;
	cJSON*value;
	char operation[NETD_PATH_MAX];
	int r;
	if(!profile)return ENOENT;
	if(link_id&&!link)return ENOENT;
	if(!link)for(size_t i=0;i<n->nlinks;i++){
		netd_link*found=&n->links[i];
		cJSON*match=cJSON_GetObjectItemCaseSensitive(profile->value,"match");
		if(!found->present||found->inhibited)continue;
		cJSON*network=cJSON_GetObjectItemCaseSensitive(profile->value,"network");
		const char*interface=net_json_string(network,"interface","");
		const char*kind=match?net_json_string(match,"kind",NULL):NULL;
		if((!kind||!strcmp(kind,found->kind))&&
		   (strchr(interface,'*')||!strcmp(interface,found->name))){
			link=found;break;
		}
	}
	if(!link)return ENODEV;
	if((r=netd_owner_get(n,msg->bus,msg->tgid,&owner)))return r;
	{
		netd_connection*existing=netd_connection_by_link(n,link->id);
		if(existing){
			netd_profile*applied=netd_profile_find(n,existing->profile);
			cJSON*network=applied?cJSON_GetObjectItemCaseSensitive(
				applied->value,"network"):NULL;
			cJSON*requested=cJSON_GetObjectItemCaseSensitive(profile->value,
				"network");
			if(!strcmp(existing->profile,profile->id)||
			   netd_network_covers(network,requested)){
				if((r=netd_connection_ref_add(n,existing,owner)))return r;
				value=cJSON_CreateObject();
				if(!value)return ENOMEM;
				cJSON_AddStringToObject(value,"operation",
					existing->operation);
				cJSON_AddStringToObject(value,"connection",existing->id);
				return netd_call_reply(call,value);
			}
			if((r=netd_stop_connection(n,existing,false,NULL,0)))return r;
		}
	}
	if((r=netd_start_connection(n,profile,link,false,operation,
		sizeof(operation))))return r;
	value=cJSON_CreateObject();
	if(!value)return ENOMEM;
	cJSON_AddStringToObject(value,"operation",operation);
	netd_connection*c=netd_connection_by_link(n,link->id);
	if(c&&(r=netd_connection_ref_add(n,c,owner))){
		(void)netd_stop_connection(n,c,true,NULL,0);
		cJSON_Delete(value);
		return r;
	}
	cJSON_AddStringToObject(value,"connection",c?c->id:"");
	r=netd_call_reply(call,value);
	cJSON_Delete(value);
	if(!r)netd_reconcile(n);
	return r;
}

static int root_disconnect(netd*n,ipcbus_call*call,const ipcbus_message*msg){
	ipcbus_view request=msg->value;
	const char*id=view_string(request,"connection");
	bool inhibit=view_bool(request,"inhibit_autoconnect",true);
	bool release=view_bool(request,"release",false);
	netd_connection*c=netd_connection_find(n,id);
	char operation[NETD_PATH_MAX]="";
	cJSON*value;
	int r;
	unsigned owner;
	if(!c)return ENOENT;
	/* A caller that only borrowed the connection lets go of its reference;
	 * the connection stops with the last one, or with an explicit stop. */
	if(release){
		if(!netd_owner_find(n,msg->bus,msg->tgid,&owner))
			return EACCES;
		netd_connection_ref_release(n,c,owner);
		if(c->references||c->autoconnect)goto reply;
	}else netd_connection_ref_clear(n,c);
	if((r=netd_stop_connection(n,c,inhibit,operation,sizeof(operation))))return r;
reply:
	value=cJSON_CreateObject();
	if(!value)return ENOMEM;
	cJSON_AddStringToObject(value,"operation",operation);
	r=netd_call_reply(call,value);
	cJSON_Delete(value);
	if(!r)netd_reconcile(n);
	return r;
}

static int root_profile_action(netd*n,ipcbus_call*call,
	const ipcbus_message*msg,const char*name){
	ipcbus_view request=msg->value;
	cJSON*input=NULL,*result=NULL;
	char error[256]="";
	const char*id=view_string(request,"profile");
	int expected=(int)view_int(request,"expected_revision",n->config_revision);
	int r;
	unsigned owner=0;
	if(!strcmp(name,"AddProfile")||!strcmp(name,"UpdateProfile")||
	   !strcmp(name,"SetPolicy")){
		if((r=net_bus_to_json(ipcbus_view_get(request,
			strcmp(name,"AddProfile")?"value":"profile"),&input)))return r;
	}
	if(!strcmp(name,"AddProfile")){
		bool ephemeral=view_bool(request,"ephemeral",false);
		if(ephemeral&&(r=netd_owner_get(n,msg->bus,msg->tgid,&owner)))
			goto done;
		r=netd_profile_add(n,input,!ephemeral,expected,&result,error,
			sizeof(error));
		if(!r&&ephemeral){
			const char*profile_id=result?net_json_string(result,"id",NULL):
				NULL;
			if(!profile_id||(r=netd_profile_own(n,profile_id,owner))){
				if(profile_id)(void)netd_profile_delete(n,profile_id,
					n->config_revision,true,false,error,
					sizeof(error));
				if(!r)r=EINVAL;
			}
		}
	}
	else if(!strcmp(name,"UpdateProfile"))r=netd_profile_update(n,id,input,
		expected,view_bool(request,"apply",false),error,sizeof(error));
	else if(!strcmp(name,"DeleteProfile"))r=netd_profile_delete(n,id,expected,
		view_bool(request,"disconnect",false),true,error,sizeof(error));
	else if(!strcmp(name,"SetPolicy"))r=netd_policy_set(n,input,expected,error,
		sizeof(error));
	else if(!strcmp(name,"GetProfile")){
		netd_profile*p=netd_profile_find(n,id);
		if(!p)r=ENOENT;
		else{
			result=cJSON_CreateObject();
			if(!result)r=ENOMEM;
			else{
				cJSON_AddItemToObject(result,"profile",
					cJSON_Duplicate(p->value,1));
				cJSON_AddNumberToObject(result,"revision",
					(double)n->config_revision);
				r=0;
			}
		}
	}else r=EOPNOTSUPP;
done:
	cJSON_Delete(input);
	if(r){
		cJSON_Delete(result);
		return netd_call_error(call,r,error[0]?error:"profile operation");
	}
	if(!result)result=cJSON_CreateObject();
	if(result){
		if(!strcmp(name,"AddProfile")){
			const char*profile_id=net_json_string(result,"id",NULL);
			cJSON*summary=cJSON_CreateObject();
			if(profile_id&&summary){
				cJSON_AddStringToObject(summary,"profile",profile_id);
				cJSON_AddNumberToObject(summary,"revision",
					(double)n->config_revision);
				cJSON_Delete(result);result=summary;
			}
		}else if(!strcmp(name,"UpdateProfile")||!strcmp(name,"DeleteProfile")||
			!strcmp(name,"SetPolicy")){
			cJSON_AddNumberToObject(result,"revision",(double)n->config_revision);
			if(!strcmp(name,"SetPolicy")){
				char operation_path[NETD_PATH_MAX];
				if(!netd_operation(n,"","done",operation_path,
					sizeof(operation_path)))
					cJSON_AddStringToObject(result,"operation",operation_path);
			}
		}
	}
	r=netd_call_reply(call,result);
	cJSON_Delete(result);
	netd_publish_profiles(n);
	netd_event(n,"config-changed",NETD_BUS_PATH,NULL,NULL);
	return r;
}

static int root_method(netd*n,const char*name,ipcbus_call*call,
	const ipcbus_message*msg){
	ipcbus_view request=msg->value;
	cJSON*value;
	char operation[NETD_PATH_MAX];
	int r;
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"root required");
	if(!strcmp(name,"Reload")){
		if((r=netd_config_load(n)))return netd_call_error(call,r,"reload");
		netd_profiles_reload(n);
		netd_reconcile(n);
		value=cJSON_CreateObject();
		if(!value)return netd_call_error(call,ENOMEM,"reload");
		cJSON_AddStringToObject(value,"operation","reload");
		r=netd_call_reply(call,value);
		cJSON_Delete(value);
		netd_event(n,"config-changed",NETD_BUS_PATH,"reload",NULL);
		return r;
	}
	if(!strcmp(name,"Connect"))return root_connect(n,call,msg);
	if(!strcmp(name,"Disconnect"))return root_disconnect(n,call,msg);
	if(!strcmp(name,"AddProfile")||!strcmp(name,"UpdateProfile")||
	   !strcmp(name,"DeleteProfile")||!strcmp(name,"GetProfile")||
	   !strcmp(name,"SetPolicy"))return root_profile_action(n,call,msg,name);
	if(!strcmp(name,"RestartChild")){
		const char*kind=view_string(request,"kind");
		if(!kind)return netd_call_error(call,EINVAL,"child kind required");
		if(!strcmp(kind,"dhcpd"))r=netd_dhcp_restart(n);
		else if(!strcmp(kind,"dnsd"))r=netd_dns_restart(n);
		else return netd_call_error(call,EOPNOTSUPP,"unsupported child");
		if(r)return netd_call_error(call,r,"restart child");
		if((r=netd_operation(n,"","running",operation,sizeof(operation))))
			return netd_call_error(call,r,"restart child");
		value=cJSON_CreateObject();
		if(!value)return netd_call_error(call,ENOMEM,"restart child");
		cJSON_AddStringToObject(value,"operation",operation);
		r=netd_call_reply(call,value);
		cJSON_Delete(value);
		return r;
	}
	if(!strcmp(name,"ConfigureDhcpServer")){
		cJSON*input=NULL,*answer;
		char error[256]="";
		int expected=(int)view_int(request,"expected_revision",
			(int64_t)n->config_revision);
		r=net_bus_to_json(ipcbus_view_get(request,"value"),&input);
		if(!r)r=netd_dhcp_configure_server(n,input,expected,error,
			sizeof(error));
		cJSON_Delete(input);
		if(r)return netd_call_error(call,r,error[0]?error:
			"configure dhcp server");
		if((answer=cJSON_CreateObject())){
			cJSON_AddNumberToObject(answer,"revision",
				(double)n->config_revision);
			cJSON_AddStringToObject(answer,"operation","dhcp-server");
			r=netd_call_reply(call,answer);
			cJSON_Delete(answer);
			return r;
		}
		return netd_call_error(call,ENOMEM,"configure dhcp server");
	}
	if(!strcmp(name,"DisableDhcpServer")){
		const char*id=view_string(request,"id");
		char error[256]="";
		cJSON*answer;
		int expected=(int)view_int(request,"expected_revision",
			(int64_t)n->config_revision);
		r=netd_dhcp_disable_server(n,id,expected,error,sizeof(error));
		if(r)return netd_call_error(call,r,error[0]?error:
			"disable dhcp server");
		if((answer=cJSON_CreateObject())){
			cJSON_AddNumberToObject(answer,"revision",
				(double)n->config_revision);
			cJSON_AddStringToObject(answer,"operation","dhcp-server");
			r=netd_call_reply(call,answer);
			cJSON_Delete(answer);
			return r;
		}
		return netd_call_error(call,ENOMEM,"disable dhcp server");
	}
	if(!strcmp(name,"SetDns")){
		cJSON*input=NULL,*answer;
		char error[256]="";
		int expected=(int)view_int(request,"expected_revision",
			(int64_t)n->config_revision);
		r=net_bus_to_json(request,&input);
		if(!r)r=netd_dns_set(n,input,expected,error,sizeof(error));
		cJSON_Delete(input);
		if(r)return netd_call_error(call,r,error[0]?error:"set dns");
		if(!(answer=cJSON_CreateObject()))
			return netd_call_error(call,ENOMEM,"set dns");
		cJSON_AddNumberToObject(answer,"revision",
			(double)n->config_revision);
		cJSON_AddStringToObject(answer,"operation","dns");
		r=netd_call_reply(call,answer);
		cJSON_Delete(answer);
		return r;
	}
	if(!strcmp(name,"FlushDns")){
		const char*name_value=view_string(request,"name");
		const char*link=view_string(request,"link");
		cJSON*answer=NULL;
		r=netd_dns_flush(n,name_value,link,&answer);
		if(r)return netd_call_error(call,r,"flush dns");
		r=netd_call_reply(call,answer);
		cJSON_Delete(answer);
		return r;
	}
	if(!strcmp(name,"SetAirplane"))return netd_call_error(call,EOPNOTSUPP,
		"airplane policy is not available");
	if(!strcmp(name,"GetPolicy")){
		cJSON*value=cJSON_CreateObject();
		if(!value)return netd_call_error(call,ENOMEM,"policy");
		cJSON_AddItemToObject(value,"value",cJSON_Duplicate(
			cJSON_GetObjectItemCaseSensitive(n->config,"policy"),1));
		cJSON_AddNumberToObject(value,"revision",(double)n->config_revision);
		r=netd_call_reply(call,value);cJSON_Delete(value);return r;
	}
	return netd_call_error(call,EOPNOTSUPP,"method not available");
}

#define ROOT_METHOD(_name) \
static int root_method_##_name(int bus,ipcbus_call*call, \
	const ipcbus_message*msg,void*data){ \
	(void)bus; \
	return root_method(data,#_name,call,msg); \
}

ROOT_METHOD(Reload)
ROOT_METHOD(Connect)
ROOT_METHOD(Disconnect)
ROOT_METHOD(AddProfile)
ROOT_METHOD(UpdateProfile)
ROOT_METHOD(DeleteProfile)
ROOT_METHOD(GetProfile)
ROOT_METHOD(SetPolicy)
ROOT_METHOD(SetAirplane)
ROOT_METHOD(RestartChild)
ROOT_METHOD(GetPolicy)
ROOT_METHOD(ConfigureDhcpServer)
ROOT_METHOD(DisableDhcpServer)
ROOT_METHOD(SetDns)
ROOT_METHOD(FlushDns)

static int link_set(netd*n,ipcbus_call*call,netd_link*link,ipcbus_view request){
	ipcbus_writer w;
	ipcbus_view value,managed=ipcbus_view_get(request,"managed");
	bool has_kernel=false;
	int r;
	(void)call;
	if(!ipcbus_view_count(request))return EINVAL;
	if(managed.at){
		bool enabled;
		if(!ipcbus_view_bool(managed,&enabled))return EINVAL;
		link->managed=enabled;
		if(!enabled){
			netd_connection*c=netd_connection_by_link(n,link->id);
			if(c)netd_stop_connection(n,c,true,NULL,0);
		}
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"kernel");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ifindex");ipcbus_write_int(&w,link->kernel.ifindex);
	ipcbus_write_key(&w,"incarnation");
	ipcbus_write_int(&w,link->kernel.incarnation);
	ipcbus_write_map_end(&w);
	value=ipcbus_view_get(request,"up");
	if(value.at){ipcbus_write_key(&w,"up");ipcbus_write_bool(&w,
		view_bool(request,"up",false));has_kernel=true;}
	value=ipcbus_view_get(request,"mtu");
	if(value.at){ipcbus_write_key(&w,"mtu");ipcbus_write_int(&w,
		view_int(request,"mtu",link->mtu));has_kernel=true;}
	value=ipcbus_view_get(request,"mac");
	if(value.at){size_t length=0;const void*mac=ipcbus_view_blob(value,&length);
		if(!mac)return EINVAL;
		ipcbus_write_key(&w,"mac");ipcbus_write_blob(&w,mac,length);
		has_kernel=true;
		{
			netd_connection*c=netd_connection_by_link(n,link->id);
			if(c)netd_stop_connection(n,c,false,NULL,0);
		}
	}
	ipcbus_write_map_end(&w);
	r=has_kernel?call_link_direct(n,link,"SetLink",&w):0;
	ipcbus_writer_fini(&w);
	return r;
}

static int call_link_direct(netd*n,netd_link*link,const char*name,
	ipcbus_writer*w){
	char path[NETD_PATH_MAX];
	snprintf(path,sizeof(path),NETD_KERNEL_BUS"/Links/%s",link->id);
	return net_bus_call_writer(n->bus,path,name,w,NULL);
}

static int link_neighbours(netd*n,ipcbus_call*call,netd_link*link,
	ipcbus_view request){
	char path[NETD_PATH_MAX];
	ipcbus_result result={0};
	int64_t family=view_int(request,"family",0);
	cJSON*array=cJSON_CreateArray(),*filtered=cJSON_CreateArray();
	int r=0;
	if(!array||!filtered){
		cJSON_Delete(array);cJSON_Delete(filtered);
		return netd_call_error(call,ENOMEM,"neighbours");
	}
	snprintf(path,sizeof(path),NETD_KERNEL_BUS"/Links/%s",link->id);
	if(ipcbus_read_property(n->bus,path,"Neighbours",&result)<0){
		cJSON_Delete(array);cJSON_Delete(filtered);
		return netd_call_error(call,errno,"neighbours");
	}
	if(result.status<0)r=-result.status;
	else if(net_bus_to_json(result.value,&array))r=ENOMEM;
	ipcbus_result_release(n->bus,&result);
	if(r){cJSON_Delete(array);cJSON_Delete(filtered);return netd_call_error(call,r,"neighbours");}
	for(cJSON*item=array->child;item;item=item->next){
		cJSON*family_item=cJSON_GetObjectItemCaseSensitive(item,"family");
		if(!family||!cJSON_IsNumber(family_item)||
		   (int)family_item->valuedouble==family)cJSON_AddItemToArray(filtered,
			cJSON_Duplicate(item,1));
	}
	cJSON_Delete(array);
	r=netd_call_reply(call,filtered);
	cJSON_Delete(filtered);
	return r;
}

static int link_neighbour_set(netd*n,ipcbus_call*call,netd_link*link,
	ipcbus_view request,bool remove){
	ipcbus_writer w;
	int r;
	(void)call;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"kernel");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ifindex");ipcbus_write_int(&w,link->kernel.ifindex);
	ipcbus_write_key(&w,"incarnation");ipcbus_write_int(&w,link->kernel.incarnation);
	ipcbus_write_map_end(&w);
	if(remove){
		ipcbus_write_key(&w,"family");ipcbus_write_int(&w,
			view_int(request,"family",0));
		ipcbus_write_key(&w,"address");ipcbus_write_string(&w,
			view_string(request,"address")?:"");
	}else{
		ipcbus_write_key(&w,"value");
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"family");ipcbus_write_int(&w,
			view_int(request,"family",0));
		ipcbus_write_key(&w,"address");ipcbus_write_string(&w,
			view_string(request,"address")?:"");
		ipcbus_write_key(&w,"hardware");{
			size_t length=0;const void*data=ipcbus_view_blob(
				ipcbus_view_get(request,"hardware"),&length);
			ipcbus_write_blob(&w,data,length);
		}
		ipcbus_write_key(&w,"permanent");ipcbus_write_bool(&w,
			view_bool(request,"permanent",true));
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	r=call_link_direct(n,link,remove?"DeleteNeighbour":"SetNeighbour",&w);
	ipcbus_writer_fini(&w);
	return r;
}

int netd_link_method(netd*netd,netd_link*link,const char*name,
	ipcbus_call*call,const ipcbus_message*msg){
	int r;
	if(!link||!link->present)return netd_call_error(call,ENOENT,"link not found");
	if(!strcmp(name,"Neighbours"))
		return link_neighbours(netd,call,link,msg->value);
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"root required");
	if(!strcmp(name,"SetLink"))r=link_set(netd,call,link,msg->value);
	else if(!strcmp(name,"SetNeighbour"))
		r=link_neighbour_set(netd,call,link,msg->value,false);
	else if(!strcmp(name,"DeleteNeighbour"))
		r=link_neighbour_set(netd,call,link,msg->value,true);
	else r=EOPNOTSUPP;
	if(r)return netd_call_error(call,r,"link action");
	if((r=netd_snapshot(netd)))return netd_call_error(call,r,"link refresh");
	netd_reconcile(netd);
	return netd_call_reply(call,NULL);
}

int netd_connection_method(netd*netd,netd_connection*c,const char*name,
	ipcbus_call*call,const ipcbus_message*msg){
	char operation[NETD_PATH_MAX];
	cJSON*value;
	int r;
	if(!c)return netd_call_error(call,ENOENT,"connection not found");
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"root required");
	if(!strcmp(name,"Disconnect"))
		r=netd_stop_connection(netd,c,view_bool(msg->value,
			"inhibit_autoconnect",true),operation,sizeof(operation));
	else if(!strcmp(name,"Renew")){
		if(!c->dhcp_started)r=EOPNOTSUPP;
		else if(c->renew_pending)r=EBUSY;
		else{
			if((r=netd_operation(netd,c->id,"running",operation,
				sizeof(operation))))return netd_call_error(call,r,"renew");
			strlcpy(c->operation,operation,sizeof(c->operation));
			c->renew_pending=true;
			r=netd_dhcp_renew_client(netd,c);
			if(r)(void)netd_operation_finish(netd,c,"failed",strerror(r));
		}
	}else if(!strcmp(name,"Reconfigure")){
		c->configured=false;
		r=netd_dhcp_stop_client(netd,c,false);
		if(!r){c->dhcp_started=false;r=netd_reconcile(netd);}
		if(!r&&(r=netd_operation(netd,c->id,"done",operation,
			sizeof(operation))))return netd_call_error(call,r,"reconfigure");
	}else r=EOPNOTSUPP;
	if(r)return netd_call_error(call,r,"connection action");
	if(!strcmp(name,"Disconnect"))netd_reconcile(netd);
	value=cJSON_CreateObject();
	if(!value)return netd_call_error(call,ENOMEM,"connection action");
	cJSON_AddStringToObject(value,"operation",operation);
	r=netd_call_reply(call,value);
	cJSON_Delete(value);
	return r;
}

int netd_method_profile(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*data){
	(void)bus;(void)msg;(void)data;
	return netd_call_error(call,EOPNOTSUPP,"profile has no methods");
}

int netd_bus_init(netd*n){
	static const struct{
		const char*name;
		ipcbus_method_cb callback;
	}root_methods[]={
		{"Reload",root_method_Reload},
		{"Connect",root_method_Connect},
		{"Disconnect",root_method_Disconnect},
		{"AddProfile",root_method_AddProfile},
		{"UpdateProfile",root_method_UpdateProfile},
		{"DeleteProfile",root_method_DeleteProfile},
		{"GetProfile",root_method_GetProfile},
		{"SetPolicy",root_method_SetPolicy},
		{"SetAirplane",root_method_SetAirplane},
		{"RestartChild",root_method_RestartChild},
		{"GetPolicy",root_method_GetPolicy},
		{"ConfigureDhcpServer",root_method_ConfigureDhcpServer},
		{"DisableDhcpServer",root_method_DisableDhcpServer},
		{"SetDns",root_method_SetDns},
		{"FlushDns",root_method_FlushDns},
		{"EditLink",netd_method_EditLink},
		{"CreateLink",netd_method_CreateLink},
		{"DeleteLink",netd_method_DeleteLink},
		{"SetMaster",netd_method_SetMaster},
		{"LinkFdb",netd_method_LinkFdb},
		{"RouteGet",netd_method_RouteGet},
		{"SocketSnapshot",netd_method_SocketSnapshot},
		{"RfkillList",netd_method_RfkillList},
		{"SetRfkill",netd_method_SetRfkill},
	};
	cJSON*temp;
	int r;
	if(ipcbus_set_policy(n->bus,NETD_BUS_PATH,0,-1)<0)return errno;
	if(ipcbus_set_mode(n->bus,0500)<0)return errno;
	n->version_prop=ipcbus_create_property(n->bus,NETD_BUS_PATH,"Version",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(n->version_prop<0||ipcbus_chmod(n->version_prop,0444)<0)return errno;
	temp=cJSON_CreateString(n->epoch);
	n->epoch_prop=net_bus_property(n->bus,NETD_BUS_PATH,"Epoch",temp);
	cJSON_Delete(temp);
	temp=cJSON_CreateNumber((double)n->generation);
	n->generation_prop=net_bus_property(n->bus,NETD_BUS_PATH,"Generation",temp);
	cJSON_Delete(temp);
	n->state_prop=ipcbus_create_property(n->bus,NETD_BUS_PATH,"State",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	n->cap_prop=ipcbus_create_property(n->bus,NETD_BUS_PATH,"Capabilities",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(n->epoch_prop<0||n->generation_prop<0||n->state_prop<0||n->cap_prop<0)
		return errno;
	if(ipcbus_chmod(n->state_prop,0444)<0||ipcbus_chmod(n->cap_prop,0444)<0)
		return errno;
	{
		cJSON*caps=cJSON_CreateArray();
		cJSON_AddItemToArray(caps,cJSON_CreateString("wired"));
		cJSON_AddItemToArray(caps,cJSON_CreateString("dhcp4-client"));
		cJSON_AddItemToArray(caps,cJSON_CreateString("wifi"));
		cJSON_AddItemToArray(caps,cJSON_CreateString("dhcp4-server"));
		cJSON_AddItemToArray(caps,cJSON_CreateString("dns-resolver"));
		cJSON_AddItemToArray(caps,cJSON_CreateString("dns-server"));
		if(n->cap_prop>=0){
			ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);
			net_json_write(&w,caps);ipcbus_property_set_writer(n->cap_prop,&w);
			ipcbus_writer_fini(&w);
		}
		cJSON_Delete(caps);
	}
	if((r=create_collection(n,"Links",&n->links_items,&n->links_events)))return r;
	if((r=create_collection(n,"Profiles",&n->profiles_items,&n->profiles_events)))return r;
	if((r=create_collection(n,"Connections",&n->connections_items,
		&n->connections_events)))return r;
	if((r=create_collection(n,"Operations",&n->operations_items,NULL)))return r;
	if((r=create_collection(n,"Modems",&n->modems_items,&n->modems_events)))
		return r;
	if((r=netd_wifi_init(n)))return r;
	{
		cJSON*dhcp=cJSON_CreateObject();
		if(!dhcp)return ENOMEM;
		cJSON_AddBoolToObject(dhcp,"ready",false);
		cJSON_AddItemToObject(dhcp,"clients",cJSON_CreateArray());
		cJSON_AddItemToObject(dhcp,"servers",cJSON_CreateArray());
		cJSON_AddItemToObject(dhcp,"last_error",cJSON_CreateObject());
		n->dhcp_state=net_bus_property(n->bus,NETD_BUS_PATH"/Dhcp","State",
			dhcp);
		cJSON_Delete(dhcp);
		if(n->dhcp_state<0)return errno;
	}
	n->root_events=create_channel(n,NETD_BUS_PATH,"Events",0444);
	if(!(n->operations=cJSON_CreateArray()))return ENOMEM;
	if(n->root_events<0)return errno;
	for(size_t i=0;i<ARRAY_SIZE(root_methods);i++)
		if((r=create_method(n,NETD_BUS_PATH,root_methods[i].name,
			root_methods[i].callback,
			!strcmp(root_methods[i].name,"LinkFdb")||
			!strcmp(root_methods[i].name,"RouteGet")||
			!strcmp(root_methods[i].name,"SocketSnapshot")||
			!strcmp(root_methods[i].name,"RfkillList")?0555:0500)))return r;
	if((r=create_method(n,NETD_BUS_PATH,"Snapshot",netd_method_snapshot,0500)))
		return r;
	return netd_publish_state(n);
}
