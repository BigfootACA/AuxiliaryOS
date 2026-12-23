/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

#define WIFI_RFKILL_BUS "/kernel/radio/rfkill"

static const char*view_string(ipcbus_view view,const char*key){
	return ipcbus_view_string(ipcbus_view_get(view,key),NULL);
}

static bool view_bool(ipcbus_view view,const char*key,bool fallback){
	bool value;
	return ipcbus_view_bool(ipcbus_view_get(view,key),&value)?value:fallback;
}

/* A NULL key reads view itself, as for array elements; ipcbus_view_get() would yield nothing. */
static int64_t view_int(ipcbus_view view,const char*key,int64_t fallback){
	int64_t value;
	return ipcbus_view_int(key?ipcbus_view_get(view,key):view,&value)?value:fallback;
}

static netd_link*link_by_name(netd*n,const char*name){
	for(size_t i=0;i<n->nlinks;i++)
		if(n->links[i].present&&!strcmp(n->links[i].name,name))
			return &n->links[i];
	return NULL;
}

static bool link_id_from_path(const char*path,char*out,size_t size){
	const char*slash;
	if(!path||!(slash=strrchr(path,'/'))||!slash[1])return false;
	return strlcpy(out,slash+1,size)<size;
}

netd_wifi*netd_wifi_find(netd*n,const char*id){
	if(!id)return NULL;
	for(size_t i=0;i<n->nwifi;i++)
		if(n->wifi[i].present&&!strcmp(n->wifi[i].id,id))
			return &n->wifi[i];
	return NULL;
}

netd_wifi*netd_wifi_by_link(netd*n,const char*link){
	if(!link)return NULL;
	for(size_t i=0;i<n->nwifi;i++)
		if(n->wifi[i].present&&!strcmp(n->wifi[i].link,link))
			return &n->wifi[i];
	return NULL;
}

static bool wifi_security(const netd_wifi*w,const char*name){
	for(size_t i=0;i<w->nsecurity;i++)
		if(!strcmp(w->security[i],name))return true;
	return false;
}

int64_t netd_wifi_profile_signal(netd*n,netd_wifi*wifi,
	const cJSON*profile){
	ipcbus_result answer={0};
	ipcbus_shm_ref ref;
	const cJSON*config=cJSON_GetObjectItemCaseSensitive(profile,"wifi");
	const char*ssid_hex=config?net_json_string(config,"ssid_hex",NULL):NULL;
	uint8_t ssid[NETD_WIFI_SSID_MAX];
	size_t ssid_len=0;
	void*map=NULL;
	int64_t signal=INT64_MIN;
	if(!n||!wifi||!wifi->present||!profile||
	   net_hex_decode(ssid_hex,ssid,sizeof(ssid),&ssid_len)||!ssid_len)
		return INT64_MIN;
	if(ipcbus_call_method(n->bus,wifi->path,"ScanResults",NULL,&answer)<0)
		return INT64_MIN;
	if(answer.status>=0&&ipcbus_view_shm(ipcbus_view_get(answer.value,
	   "results"),&ref)&&!ipcbus_shm_map(&ref,false,&map)){
		ipcbus_view list=ipcbus_view_root(map,ref.size,NULL);
		for(size_t i=0;i<ipcbus_view_count(list);i++){
			ipcbus_view bss=ipcbus_view_at(list,i);
			size_t length=0;
			const void*candidate=ipcbus_view_blob(
				ipcbus_view_get(bss,"ssid"),&length);
			int64_t value=0;
			if(!candidate||length!=ssid_len||memcmp(candidate,ssid,length))
				continue;
			if(ipcbus_view_int(ipcbus_view_get(bss,"signal_mbm"),&value)&&
			   value>signal)signal=value;
		}
		ipcbus_shm_unmap(&ref,map);
	}
	ipcbus_result_release(n->bus,&answer);
	return signal;
}

static cJSON*wifi_info_json(netd*n,netd_wifi*w){
	cJSON*info=cJSON_CreateObject(),*security=cJSON_CreateArray();
	cJSON*frequencies=cJSON_CreateArray();
	ipcbus_result result={0};
	if(!info||!security||!frequencies){
		cJSON_Delete(info);cJSON_Delete(security);cJSON_Delete(frequencies);
		return NULL;
	}
	cJSON_AddStringToObject(info,"id",w->id);
	cJSON_AddStringToObject(info,"ifname",w->ifname);
	cJSON_AddStringToObject(info,"link",w->link);
	for(size_t i=0;i<w->nsecurity;i++)
		cJSON_AddItemToArray(security,cJSON_CreateString(w->security[i]));
	cJSON_AddItemToObject(info,"security",security);
	if(!ipcbus_read_property(n->bus,w->phy,"Regulatory",&result)&&
	   result.status>=0){
		ipcbus_view channels=result.value;
		cJSON*regulatory=NULL;
		if(!net_bus_to_json(channels,&regulatory))cJSON_AddItemToObject(info,"regulatory",regulatory);
		for(size_t i=0;i<ipcbus_view_count(channels);i++){
			int64_t frequency=view_int(ipcbus_view_at(channels,i),
				"frequency",0);
			if(frequency>0)
				cJSON_AddItemToArray(frequencies,cJSON_CreateNumber(
					(double)frequency));
		}
	}
	ipcbus_result_release(n->bus,&result);
	cJSON_AddItemToObject(info,"frequencies",frequencies);
	return info;
}

const char*netd_wifi_kernel_security(const char*security){
	/* The kernel negotiates the legacy TKIP group under plain PSK. */
	return security&&!strcmp(security,"psk-tkip")?"psk":security;
}

cJSON*netd_wifi_state_json(netd*n,netd_wifi*w){
	cJSON*state=cJSON_CreateObject(),*error;
	char ssid_hex[NETD_WIFI_SSID_MAX*2+1]="";
	char*hex=NULL;
	if(!state)return NULL;
	cJSON_AddStringToObject(state,"id",w->id);
	cJSON_AddStringToObject(state,"ifname",w->ifname);
	cJSON_AddStringToObject(state,"epoch",n->epoch);
	cJSON_AddNumberToObject(state,"generation",(double)n->generation);
	cJSON_AddStringToObject(state,"link",w->link);
	cJSON_AddStringToObject(state,"state",w->state);
	cJSON_AddStringToObject(state,"authentication",w->authentication);
	cJSON_AddBoolToObject(state,"authorized",w->authorized);
	cJSON_AddBoolToObject(state,"scanning",w->scanning);
	cJSON_AddNumberToObject(state,"scan_cookie",(double)w->scan_cookie);
	cJSON_AddNumberToObject(state,"scan_generation",(double)w->scan_generation);
	if(w->ssid_len&&(hex=net_hex_encode(w->ssid,w->ssid_len))){
		strlcpy(ssid_hex,hex,sizeof(ssid_hex));
		free(hex);
	}
	cJSON_AddStringToObject(state,"ssid_hex",ssid_hex);
	if(w->frequency>0)
		cJSON_AddNumberToObject(state,"frequency",(double)w->frequency);
	if(w->signal_mbm)
		cJSON_AddNumberToObject(state,"signal_mbm",(double)w->signal_mbm);
	cJSON_AddBoolToObject(state,"blocked_soft",w->blocked_soft);
	cJSON_AddBoolToObject(state,"blocked_hard",w->blocked_hard);
	{
		netd_connection*c=netd_connection_by_link(n,w->link);
		if(c){
			netd_profile*profile=netd_profile_find(n,c->profile);
			cJSON*summary=profile?netd_profile_summary_json(n,profile):NULL;
			cJSON_AddStringToObject(state,"connection",c->id);
			if(summary)cJSON_AddItemToObject(state,"profile",summary);
		}
	}
	error=cJSON_CreateObject();
	if(error){
		cJSON_AddNumberToObject(error,"code",w->last_error[0]?EIO:0);
		cJSON_AddStringToObject(error,"name",w->last_error[0]?"Failed":"None");
		cJSON_AddStringToObject(error,"message",w->last_error);
		cJSON_AddItemToObject(state,"last_error",error);
	}
	return state;
}

static int wifi_publish_state(netd*n,netd_wifi*w,const char*kind){
	cJSON*state=netd_wifi_state_json(n,w);
	ipcbus_writer writer;
	uint64_t hash;
	int r;
	if(!state)return ENOMEM;
	hash=netd_json_hash(state);
	if(w->state_hash_valid&&w->state_hash==hash){
		cJSON_Delete(state);
		return 0;
	}
	ipcbus_writer_init(&writer,NULL,0);
	r=net_json_write(&writer,state);
	if(!r)r=ipcbus_property_set_writer(w->state_prop,&writer);
	ipcbus_writer_fini(&writer);
	if(!r){
		w->state_hash=hash;
		w->state_hash_valid=true;
		if(w->events>=0)net_bus_publish(w->events,state);
	}
	(void)kind;
	cJSON_Delete(state);
	return r<0?errno:0;
}

static void wifi_destroy(netd*n,netd_wifi*w){
	if(w->info_prop>=0)ipcbus_close(w->info_prop);
	if(w->state_prop>=0)ipcbus_close(w->state_prop);
	if(w->events>=0)ipcbus_close(w->events);
	if(w->state_watch>=0)ipcbus_close(w->state_watch);
	if(w->scan>=0)ipcbus_close(w->scan);
	if(w->scan_results>=0)ipcbus_close(w->scan_results);
	if(w->connect>=0)ipcbus_close(w->connect);
	if(w->join>=0)ipcbus_close(w->join);
	if(w->disconnect>=0)ipcbus_close(w->disconnect);
	if(w->forget>=0)ipcbus_close(w->forget);
	if(w->set_credential>=0)ipcbus_close(w->set_credential);
	if(w->set_blocked>=0)ipcbus_close(w->set_blocked);
	(void)n;
	memset(w,0,sizeof(*w));
	w->info_prop=w->state_prop=w->events=w->state_watch=-1;
	w->scan=w->scan_results=w->join=w->connect=w->disconnect=-1;
	w->forget=w->set_credential=w->set_blocked=-1;
}

static int wifi_method_Scan(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
static int wifi_method_ScanResults(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
static int wifi_method_Join(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
static int wifi_method_Connect(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
static int wifi_method_Disconnect(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
static int wifi_method_Forget(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
static int wifi_method_SetCredential(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
static int wifi_method_SetBlocked(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);

static int wifi_create_objects(netd*n,netd_wifi*w){
	const struct{const char*name;ipcbus_method_cb callback;
		uint32_t flags;mode_t mode;int*handle;}methods[]={
		{"Scan",wifi_method_Scan,0,0555,&w->scan},
		{"ScanResults",wifi_method_ScanResults,0,0555,&w->scan_results},
		{"Join",wifi_method_Join,IPCBUS_REG_SECRET,0555,&w->join},
		{"Connect",wifi_method_Connect,0,0555,&w->connect},
		{"Disconnect",wifi_method_Disconnect,0,0555,&w->disconnect},
		{"Forget",wifi_method_Forget,0,0555,&w->forget},
		{"SetCredential",wifi_method_SetCredential,IPCBUS_REG_SECRET,0555,
			&w->set_credential},
		{"SetBlocked",wifi_method_SetBlocked,0,0555,&w->set_blocked},
	};
	char path[NETD_PATH_MAX];
	cJSON*value=NULL;
	ipcbus_writer writer;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Wifi/%s",w->id);
	if(!(value=wifi_info_json(n,w)))return ENOMEM;
	ipcbus_writer_init(&writer,NULL,0);
	net_json_write(&writer,value);
	w->info_prop=ipcbus_create_property_writer(n->bus,path,"Info",
		IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);cJSON_Delete(value);
	if(w->info_prop<0||ipcbus_chmod(w->info_prop,0444)<0)return errno;
	if(!(value=netd_wifi_state_json(n,w)))return ENOMEM;
	ipcbus_writer_init(&writer,NULL,0);
	net_json_write(&writer,value);
	w->state_prop=ipcbus_create_property_writer(n->bus,path,"State",
		IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);cJSON_Delete(value);
	w->events=ipcbus_create_channel(n->bus,path,"Events");
	if(w->state_prop<0||w->events<0)return errno;
	if(ipcbus_chmod(w->state_prop,0444)<0||ipcbus_chmod(w->events,0444)<0)
		return errno;
	for(size_t i=0;i<ARRAY_SIZE(methods);i++){
		int handle=ipcbus_create_method_ex(n->bus,path,methods[i].name,
			methods[i].flags,methods[i].callback,w);
		if(handle<0||ipcbus_chmod(handle,methods[i].mode)<0)return errno;
		*methods[i].handle=handle;
	}
	return 0;
}

static int wifi_security_read(netd*n,netd_wifi*w){
	ipcbus_result result={0};
	bool sae=false,mfp=false,tkip=false;
	w->nsecurity=0;
	strlcpy(w->security[w->nsecurity++],"open",16);
	strlcpy(w->security[w->nsecurity++],"psk",16);
	strlcpy(w->security[w->nsecurity++],"psk-sha256",16);
	if(ipcbus_read_property(n->bus,w->phy,"Info",&result)<0)return 0;
	if(result.status<0)goto done;
	ipcbus_view types=ipcbus_view_get(result.value,"auth_types");
	for(size_t i=0;i<ipcbus_view_count(types);i++)
		if(view_int(ipcbus_view_at(types,i),NULL,0)==3)sae=true;
	mfp=view_bool(result.value,"mfp",false);
	/* A radio that lists TKIP can join CCMP networks under a legacy TKIP group. */
	ipcbus_view ciphers=ipcbus_view_get(result.value,"ciphers");
	for(size_t i=0;i<ipcbus_view_count(ciphers);i++)
		if(view_int(ipcbus_view_at(ciphers,i),NULL,0)==0x000fac02)
			tkip=true;
done:
	ipcbus_result_release(n->bus,&result);
	if(sae&&mfp&&w->nsecurity<ARRAY_SIZE(w->security))
		strlcpy(w->security[w->nsecurity++],"sae",16);
	if(tkip&&w->nsecurity<ARRAY_SIZE(w->security))
		strlcpy(w->security[w->nsecurity++],"psk-tkip",16);
	return 0;
}

static int wifi_state_read(netd*n,netd_wifi*w,bool*publish){
	ipcbus_result result={0};
	ipcbus_view value;
	const void*bssid;
	size_t length=0;
	int64_t sequence=-1;
	int r;
	*publish=false;
	if(ipcbus_read_property(n->bus,w->path,"State",&result)<0){
		if(errno==ENOENT){ipcbus_result_release(n->bus,&result);return 0;}
		return errno;
	}
	if(result.status<0){r=-result.status;ipcbus_result_release(n->bus,&result);return r;}
	value=result.value;
	sequence=view_int(value,"sequence",0);
	if(sequence!=w->sequence)*publish=true;
	w->sequence=sequence;
	{
		const char*state=view_string(value,"state");
		const char*authentication=view_string(value,"authentication");
		bool authorized=view_bool(value,"authorized",false);
		bool scanning=view_bool(value,"scanning",false);
		int64_t cookie=view_int(value,"scan_cookie",0);
		int64_t generation=view_int(value,"scan_generation",0);
		int64_t frequency=view_int(value,"frequency",0);
		int error=(int)view_int(value,"error",0);
		if(state&&strcmp(state,w->state)){
			strlcpy(w->state,state,sizeof(w->state));*publish=true;
		}
		if(authentication&&strcmp(authentication,w->authentication)){
			strlcpy(w->authentication,authentication,
				sizeof(w->authentication));*publish=true;
		}
		if(authorized!=w->authorized){w->authorized=authorized;*publish=true;}
		if(scanning!=w->scanning){w->scanning=scanning;*publish=true;}
		if(cookie!=w->scan_cookie){w->scan_cookie=cookie;*publish=true;}
		if(generation!=w->scan_generation){
			w->scan_generation=generation;*publish=true;
		}
		w->frequency=frequency;
		if(error>0&&error<4096){
			strlcpy(w->last_error,strerror(error),sizeof(w->last_error));
			*publish=true;
		}else if(!error&&w->last_error[0]){
			w->last_error[0]=0;*publish=true;
		}
	}
	bssid=ipcbus_view_blob(ipcbus_view_get(value,"bssid"),&length);
	w->bssid_len=length==6?6:0;
	if(w->bssid_len)memcpy(w->bssid,bssid,6);
	ipcbus_result_release(n->bus,&result);
	return 0;
}

static int wifi_radio(netd*n,netd_wifi*w,char*path,size_t size){
	ipcbus_result res={0};
	if(!path||!size){errno=EINVAL;return EINVAL;}
	path[0]=0;
	if(ipcbus_read_property(n->bus,w->phy,"Rfkill",&res)<0)return errno;
	if(res.status<0){int r=-res.status;ipcbus_result_release(n->bus,&res);return r;}
	if(ipcbus_view_type(res.value)==IPCBUS_TYPE_NULL){
		ipcbus_result_release(n->bus,&res);
		return 0;
	}
	const char*name=ipcbus_view_string(res.value,NULL);
	int e=!name?ENODEV:strncmp(name,WIFI_RFKILL_BUS "/",sizeof(WIFI_RFKILL_BUS))?EPROTO:
		strlcpy(path,name,size)>=size?ENAMETOOLONG:0;
	ipcbus_result_release(n->bus,&res);
	return e;
}

static int wifi_rfkill_read(netd*n,netd_wifi*w){
	ipcbus_result*result=calloc(1,sizeof(*result));
	char path[IPCBUS_PATH_MAX];
	bool soft,hard;
	int r;
	if(!result)return -ENOMEM;
	if((r=wifi_radio(n,w,path,sizeof(path)))){
		r=-r;
		goto out;
	}
	if(!path[0]){r=0;goto out;}
	if(ipcbus_read_property(n->bus,path,"SoftBlocked",result)<0||
	   result->status<0||!ipcbus_view_bool(result->value,
	   &soft)){
		r=-(result->status<0?-result->status:errno?errno:EIO);
		goto out;
	}
	ipcbus_result_release(n->bus,result);
	if(ipcbus_read_property(n->bus,path,"HardBlocked",result)<0||
	   result->status<0||!ipcbus_view_bool(result->value,
	   &hard)){
		r=-(result->status<0?-result->status:errno?errno:EIO);
		goto out;
	}
	if(soft!=w->blocked_soft||hard!=w->blocked_hard){
		w->blocked_soft=soft;
		w->blocked_hard=hard;
		r=1;
	}else r=0;
out:
	ipcbus_result_release(n->bus,result);
	free(result);
	return r;
}
static netd_wifi*wifi_slot(netd*n,const char*path){
	for(size_t i=0;i<n->nwifi;i++)
		if(n->wifi[i].present&&!strcmp(n->wifi[i].path,path))
			return &n->wifi[i];
	for(size_t i=0;i<n->nwifi;i++)
		if(!n->wifi[i].present)return &n->wifi[i];
	if(n->nwifi>=ARRAY_SIZE(n->wifi))return NULL;
	{
		netd_wifi*w=&n->wifi[n->nwifi++];
		memset(w,0,sizeof(*w));
		w->info_prop=w->state_prop=w->events=w->state_watch=-1;
		w->scan=w->scan_results=w->join=w->connect=w->disconnect=-1;
		w->forget=w->set_credential=w->set_blocked=-1;
		return w;
	}
}

/* A scan starts and ends without a link event, so follow the radio's own State. */
static void wifi_state_event(int bus,int sub,const ipcbus_message*msg,void*data){
	netd_wifi*w=data;
	bool publish=false;
	(void)bus;
	if(sub!=w->state_watch)return;
	if(msg->type==IPCBUS_MSG_HANGUP){
		w->state_watch=-1;
		ipcbus_close(sub);
		return;
	}
	if(msg->type!=IPCBUS_MSG_UP&&msg->type!=IPCBUS_MSG_CHANGED)return;
	if(!wifi_state_read(w->netd,w,&publish)&&publish)
		wifi_publish_state(w->netd,w,"state-changed");
}

static int wifi_probe(netd*n,const char*phy){
	char path[NETD_PATH_MAX];
	char link_id[NETD_ID_MAX]="";
	ipcbus_result result={0};
	ipcbus_result interface_result={0};
	netd_wifi*w;
	netd_link*link;
	char ifname[IFNAMSIZ];
	const char*interface_path=NULL;
	bool publish=false;
	int r=0;
	snprintf(path,sizeof(path),"/kernel/wireless/%s",phy);
	if(ipcbus_read_property(n->bus,path,"Info",&result)<0){
		if(errno==ENOENT){
			for(size_t i=0;i<n->nwifi;i++)
				if(n->wifi[i].present&&!strcmp(n->wifi[i].phy,path)){
					wifi_destroy(n,&n->wifi[i]);
					n->wifi[i].present=false;
				}
			return 0;
		}
		return errno;
	}
	if(result.status<0){
		r=-result.status;ipcbus_result_release(n->bus,&result);return r;
	}
	const char*interface=view_string(result.value,"interface");
	bool valid=interface&&*interface&&strlcpy(ifname,interface,sizeof(ifname))<sizeof(ifname);
	ipcbus_result_release(n->bus,&result);
	if(!valid)return 0;
	link=link_by_name(n,ifname);
	if(!link){
		if(ipcbus_read_property(n->bus,path,"NetworkInterface",
			&interface_result)>=0&&interface_result.status>=0)
			interface_path=ipcbus_view_string(interface_result.value,NULL);
		if(!link_id_from_path(interface_path,link_id,sizeof(link_id))){
			ipcbus_result_release(n->bus,&interface_result);
			return 0;
		}
	}
	ipcbus_result_release(n->bus,&interface_result);
	snprintf(path,sizeof(path),"/kernel/wireless/%s",ifname);
	if(!(w=wifi_slot(n,path)))return ENOSPC;
	if(!w->present){
		memset(w,0,sizeof(*w));
		w->netd=n;w->info_prop=w->state_prop=w->events=w->state_watch=-1;
		w->scan=w->scan_results=w->join=w->connect=w->disconnect=-1;
		w->forget=w->set_credential=w->set_blocked=-1;
		strlcpy(w->path,path,sizeof(w->path));
		snprintf(w->phy,sizeof(w->phy),"/kernel/wireless/%s",phy);
		snprintf(w->id,sizeof(w->id),"w%s",phy);
		w->present=true;
		publish=true;
	}
	strlcpy(w->link,link?link->id:link_id,sizeof(w->link));
	strlcpy(w->ifname,ifname,sizeof(w->ifname));
	if(link)(void)netd_link_set_kind(n,link,"wifi");
	(void)wifi_security_read(n,w);
	r=wifi_state_read(n,w,&publish);
	if(r){
		wifi_destroy(n,w);w->present=false;
		return r;
	}
	r=wifi_rfkill_read(n,w);
	if(r<0){
		wifi_destroy(n,w);w->present=false;
		return -r;
	}
	if(r)publish=true;
	if(w->info_prop<0){
		if((r=wifi_create_objects(n,w)))return r;
		publish=true;
	}
	if(publish)wifi_publish_state(n,w,"state-changed");
	if(w->state_watch<0)
		w->state_watch=ipcbus_watch_property(n->bus,w->path,"State",wifi_state_event,w);
	return w->state_watch<0?errno:0;
}

int netd_wifi_init(netd*n){
	ipcbus_writer writer;
	cJSON*empty=cJSON_CreateObject();
	int r;
	n->wifi_items=n->wifi_events=-1;
	for(size_t i=0;i<ARRAY_SIZE(n->wifi);i++){
		n->wifi[i].info_prop=n->wifi[i].state_prop=n->wifi[i].events=-1;
		n->wifi[i].state_watch=-1;
		n->wifi[i].scan=n->wifi[i].scan_results=-1;
		n->wifi[i].join=n->wifi[i].connect=n->wifi[i].disconnect=n->wifi[i].forget=-1;
		n->wifi[i].set_credential=n->wifi[i].set_blocked=-1;
	}
	if(!empty)return ENOMEM;
	cJSON_AddItemToObject(empty,"Items",cJSON_CreateArray());
	ipcbus_writer_init(&writer,NULL,0);net_json_write(&writer,empty);
	n->wifi_items=ipcbus_create_property_writer(n->bus,NETD_BUS_PATH"/Wifi",
		"Items",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);cJSON_Delete(empty);
	n->wifi_events=ipcbus_create_channel(n->bus,NETD_BUS_PATH"/Wifi",
		"Events");
	if(n->wifi_items<0||n->wifi_events<0)return errno;
	if(ipcbus_chmod(n->wifi_items,0444)<0||
	   ipcbus_chmod(n->wifi_events,0444)<0)return errno;
	return (r=0);
}

int netd_wifi_poll(netd*n){
	ipcbus_result*result=calloc(1,sizeof(*result));
	bool seen[NETD_MAX_WIFI]={0};
	bool listed=false;
	int r=0;
	if(!result)return ENOMEM;
	if(ipcbus_call_method(n->bus,"/kernel/wireless","Phys",NULL,result)>=0&&
	   result->status>=0){
		listed=true;
		for(size_t i=0;i<ipcbus_view_count(result->value);i++){
			const char*phy=ipcbus_view_string(ipcbus_view_at(result->value,
				i),NULL);
			char phy_path[NETD_PATH_MAX];
			int rr;
			if(!phy)continue;
			rr=wifi_probe(n,phy);
			/* Radios keep the phy's full object path. */
			snprintf(phy_path,sizeof(phy_path),"/kernel/wireless/%s",phy);
			for(size_t j=0;j<n->nwifi;j++)if(n->wifi[j].present&&
			   !strcmp(n->wifi[j].phy,phy_path))seen[j]=true;
			if(rr&&rr!=ENODEV)r=rr;
		}
	}
	ipcbus_result_release(n->bus,result);
	free(result);
	for(size_t i=0;listed&&i<n->nwifi;i++)
		if(n->wifi[i].present&&!seen[i]){
			wifi_destroy(n,&n->wifi[i]);
			n->wifi[i].present=false;
		}
	{
		cJSON*items=cJSON_CreateArray();
		if(items){
			for(size_t i=0;i<n->nwifi;i++)if(n->wifi[i].present){
				cJSON*item=cJSON_CreateObject();
				if(!item)continue;
				cJSON_AddStringToObject(item,"id",n->wifi[i].id);
				cJSON_AddStringToObject(item,"link",n->wifi[i].link);
				cJSON_AddItemToArray(items,item);
			}
			{
				cJSON*value=cJSON_CreateObject();
				if(value){
					uint64_t hash;
					bool changed;
					cJSON_AddItemToObject(value,"Items",items);
					hash=netd_json_hash(value);
					changed=!n->wifi_items_hash_valid||n->wifi_items_hash!=hash;
					if(changed){
						n->wifi_items_hash=hash;
						n->wifi_items_hash_valid=true;
						if(n->wifi_events>=0)net_bus_publish(n->wifi_events,value);
						if(n->wifi_items>=0){
							ipcbus_writer writer;
							ipcbus_writer_init(&writer,NULL,0);
							net_json_write(&writer,value);
							ipcbus_property_set_writer(n->wifi_items,&writer);
							ipcbus_writer_fini(&writer);
						}
					}
					cJSON_Delete(value);
				}
			}
		}
	}
	return r;
}

bool netd_wifi_authorized(netd*n,netd_wifi*w){
	bool publish=false;
	if(!w||!w->present)return false;
	(void)wifi_state_read(n,w,&publish);
	if(publish)wifi_publish_state(n,w,"state-changed");
	return w->authorized;
}

int netd_wifi_blocked(netd*n,netd_wifi*w){
	int r;
	if(!w||!w->present)return ENODEV;
	r=wifi_rfkill_read(n,w);
	if(r<0||w->blocked_soft||w->blocked_hard)return EACCES;
	return 0;
}

int netd_wifi_connect(netd*n,netd_wifi*wifi,const char*profile_id){
	netd_profile*profile=netd_profile_find(n,profile_id);
	cJSON*network=profile?cJSON_GetObjectItemCaseSensitive(profile->value,
		"wifi"):NULL;
	const char*ssid_hex=net_json_string(network,"ssid_hex",NULL);
	const char*security=net_json_string(network,"security","open");
	uint8_t ssid[NETD_WIFI_SSID_MAX],credential[NETD_WIFI_CREDENTIAL_MAX];
	char type[16]="";
	size_t ssid_len=0,credential_len=0;
	ipcbus_writer writer;
	int r;
	if(!wifi||!wifi->present)return ENODEV;
	if(!profile||!network||strcmp(profile->type,"wifi"))return EINVAL;
	if((r=netd_wifi_blocked(n,wifi)))return r;
	if((r=net_hex_decode(ssid_hex,ssid,sizeof(ssid),&ssid_len)))return r;
	if(!ssid_len||ssid_len>NETD_WIFI_SSID_MAX)return EINVAL;
	if(strcmp(security,"open")&&strcmp(security,"psk")&&
	   strcmp(security,"psk-sha256")&&strcmp(security,"sae")&&
	   strcmp(security,"psk-tkip"))return EOPNOTSUPP;
	/* The radio's own list gates psk-tkip to drivers that offer TKIP. */
	if(!wifi_security(wifi,security))return EOPNOTSUPP;
	if(strcmp(security,"open")){
		r=netd_secret_load(n,profile->id,type,sizeof(type),credential,
			sizeof(credential),&credential_len);
		if(r)goto fail;
		if(strcmp(type,"passphrase")&&strcmp(type,"pmk")){
			r=EINVAL;
			goto fail;
		}
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"ssid");ipcbus_write_blob(&writer,ssid,ssid_len);
	ipcbus_write_key(&writer,"security");
	ipcbus_write_string(&writer,netd_wifi_kernel_security(security));
	ipcbus_write_key(&writer,"reconnect");ipcbus_write_bool(&writer,false);
	if(strcmp(security,"open")){
		ipcbus_write_key(&writer,"credential");
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"type");ipcbus_write_string(&writer,type);
		ipcbus_write_key(&writer,"value");
		ipcbus_write_blob(&writer,credential,credential_len);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_map_end(&writer);
	r=net_bus_call_writer(n->bus,wifi->path,"Connect",&writer,NULL);
	if(writer.buf)memset(writer.buf,0,writer.len);
	ipcbus_writer_fini(&writer);
	memset(credential,0,sizeof(credential));
	if(!r){
		memcpy(wifi->ssid,ssid,ssid_len);
		wifi->ssid_len=ssid_len;
		strlcpy(wifi->state,"connecting",sizeof(wifi->state));
		wifi->last_error[0]=0;
		wifi_publish_state(n,wifi,"state-changed");
	}
	return r;
fail:
	memset(credential,0,sizeof(credential));
	return r;
}

int netd_wifi_disconnect(netd*n,netd_wifi*wifi){
	ipcbus_value*args=ipcbus_value_map();
	int r;
	if(!wifi||!wifi->present)return ENODEV;
	if(!strcmp(wifi->state,"idle"))return 0;
	if(!args)return ENOMEM;
	ipcbus_value_set(args,"reason",ipcbus_value_int(3));
	r=net_bus_call(n->bus,wifi->path,"Disconnect",args,NULL);
	ipcbus_value_free(args);
	if(!r){
		strlcpy(wifi->state,"idle",sizeof(wifi->state));
		wifi->authorized=false;
		wifi->ssid_len=0;
		wifi->bssid_len=0;
		wifi->last_error[0]=0;
		wifi_publish_state(n,wifi,"state-changed");
	}
	return r;
}

static int wifi_rfkill_set(netd*n,netd_wifi*w,bool blocked){
	ipcbus_value*value;
	char path[IPCBUS_PATH_MAX];
	int r;
	if((r=wifi_radio(n,w,path,sizeof(path))))return r;
	if(!path[0])return EOPNOTSUPP;
	value=ipcbus_value_bool(blocked);
	if(!value)return ENOMEM;
	r=ipcbus_write_property(n->bus,path,"SoftBlocked",value)<0?errno:0;
	ipcbus_value_free(value);
	return r;
}
static int wifi_error(ipcbus_call*call,int error,const char*message){
	return netd_call_error(call,error,message);
}

static int wifi_scan(netd*n,netd_wifi*w,ipcbus_call*call,
	const ipcbus_message*msg){
	ipcbus_view request=msg->value;
	size_t ssid_len=0,frequencies=0;
	const void*ssid=ipcbus_view_blob(ipcbus_view_get(request,"ssid"),&ssid_len);
	ipcbus_view list=ipcbus_view_get(request,"frequencies");
	ipcbus_writer args;
	ipcbus_result answer={0};
	cJSON*result=NULL,*reply=NULL;
	char operation[NETD_PATH_MAX];
	int64_t cookie=0;
	int r;
	if(!ssid&&(ssid=ipcbus_view_string(ipcbus_view_get(request,"ssid"),
		&ssid_len))==NULL)ssid_len=0;
	if(ssid_len>NETD_WIFI_SSID_MAX)return wifi_error(call,EINVAL,"ssid");
	if(w->blocked_soft||w->blocked_hard)
		return wifi_error(call,EACCES,"radio blocked");
	if(w->scanning&&w->scan_operation[0]){
		if(!(reply=cJSON_CreateObject()))return wifi_error(call,ENOMEM,"scan");
		cJSON_AddStringToObject(reply,"operation",w->scan_operation);
		cJSON_AddNumberToObject(reply,"scan_cookie",(double)w->scan_cookie);
		r=netd_call_reply(call,reply);
		cJSON_Delete(reply);
		return r;
	}
	if(ipcbus_view_count(list)>32)
		return wifi_error(call,EINVAL,"too many frequencies");
	for(size_t i=0;i<ipcbus_view_count(list);i++)
		if(view_int(ipcbus_view_at(list,i),NULL,0)<=0)
			return wifi_error(call,EINVAL,"frequency");
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	if(ssid_len){
		ipcbus_write_key(&args,"ssid");
		ipcbus_write_blob(&args,ssid,ssid_len);
	}
	ipcbus_write_key(&args,"active");
	ipcbus_write_bool(&args,view_bool(request,"active",true));
	if(ipcbus_view_count(list)){
		ipcbus_write_key(&args,"frequencies");
		ipcbus_write_array_begin(&args);
		for(size_t i=0;i<ipcbus_view_count(list);i++){
			ipcbus_write_int(&args,view_int(ipcbus_view_at(list,i),NULL,0));
			frequencies++;
		}
		ipcbus_write_array_end(&args);
	}
	ipcbus_write_map_end(&args);
	r=ipcbus_call_method_writer(n->bus,w->path,"Scan",&args,&answer);
	ipcbus_writer_fini(&args);
	if(r<0){ipcbus_result_release(n->bus,&answer);return wifi_error(call,errno,"scan");}
	if(answer.status<0){r=-answer.status;ipcbus_result_release(n->bus,&answer);
		return wifi_error(call,r,"scan");}
	(void)ipcbus_view_int(answer.value,&cookie);
	ipcbus_result_release(n->bus,&answer);
	if(!(result=cJSON_CreateObject()))return wifi_error(call,ENOMEM,"scan");
	cJSON_AddNumberToObject(result,"scan_cookie",(double)cookie);
	if((r=netd_operation_action_result(n,"wifi-scan",w->id,"done",result,
		operation,sizeof(operation)))){
		cJSON_Delete(result);
		return wifi_error(call,r,"scan operation");
	}
	cJSON_Delete(result);
	strlcpy(w->scan_operation,operation,sizeof(w->scan_operation));
	if(!(reply=cJSON_CreateObject()))return wifi_error(call,ENOMEM,"scan");
	cJSON_AddStringToObject(reply,"operation",operation);
	cJSON_AddNumberToObject(reply,"scan_cookie",(double)cookie);
	r=netd_call_reply(call,reply);
	cJSON_Delete(reply);
	(void)frequencies;
	return r;
}

static int wifi_connect(netd*n,netd_wifi*w,ipcbus_call*call,
	const ipcbus_message*msg){
	const char*id=view_string(msg->value,"profile");
	netd_profile*profile=id?netd_profile_find(n,id):NULL;
	netd_link*link=netd_link_find(n,w->link);
	char operation[NETD_PATH_MAX];
	cJSON*reply;
	int r;
	if(!profile)return wifi_error(call,ENOENT,"profile");
	if(strcmp(profile->type,"wifi"))return wifi_error(call,EINVAL,"profile type");
	if(!link||!link->present)return wifi_error(call,ENODEV,"link");
	if((r=netd_start_connection(n,profile,link,false,operation,
		sizeof(operation))))return wifi_error(call,r,"connect");
	(void)netd_reconcile(n);
	if(!(reply=cJSON_CreateObject()))return wifi_error(call,ENOMEM,"connect");
	cJSON_AddStringToObject(reply,"operation",operation);
	{
		netd_connection*c=netd_connection_by_link(n,link->id);
		cJSON_AddStringToObject(reply,"connection",c?c->id:"");
	}
	r=netd_call_reply(call,reply);
	cJSON_Delete(reply);
	return r;
}

static int wifi_disconnect(netd*n,netd_wifi*w,ipcbus_call*call){
	netd_connection*c=netd_connection_by_link(n,w->link);
	char operation[NETD_PATH_MAX];
	cJSON*reply;
	int r;
	if(c){
		if((r=netd_stop_connection(n,c,true,operation,sizeof(operation))))
			return wifi_error(call,r,"disconnect");
	}else{
		if((r=netd_wifi_disconnect(n,w)))return wifi_error(call,r,"disconnect");
		operation[0]=0;
	}
	(void)netd_reconcile(n);
	if(!(reply=cJSON_CreateObject()))return wifi_error(call,ENOMEM,"disconnect");
	if(operation[0])cJSON_AddStringToObject(reply,"operation",operation);
	r=netd_call_reply(call,reply);
	cJSON_Delete(reply);
	return r;
}

static int wifi_forget(netd*n,netd_wifi*w,ipcbus_call*call,
	const ipcbus_message*msg){
	const char*id=view_string(msg->value,"profile");
	int64_t expected;
	char error[256]="",operation[NETD_PATH_MAX];
	cJSON*reply;
	int r;
	if(!id)return wifi_error(call,EINVAL,"profile");
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"expected_revision"),
		&expected)||expected<1||(uint64_t)expected!=n->config_revision)
		return wifi_error(call,ESTALE,"revision");
	if((r=netd_profile_delete(n,id,(int)expected,true,true,error,
		sizeof(error))))return wifi_error(call,r,error);
	if((r=netd_secret_remove(n,id)))return wifi_error(call,r,"secret");
	if((r=netd_operation_action(n,"wifi-forget",w->id,"done",operation,
		sizeof(operation))))return wifi_error(call,r,"forget");
	if(!(reply=cJSON_CreateObject()))return wifi_error(call,ENOMEM,"forget");
	cJSON_AddNumberToObject(reply,"revision",(double)n->config_revision);
	cJSON_AddStringToObject(reply,"operation",operation);
	r=netd_call_reply(call,reply);
	cJSON_Delete(reply);
	return r;
}

static int wifi_set_credential(netd*n,netd_wifi*w,ipcbus_call*call,
	const ipcbus_message*msg){
	const char*id=view_string(msg->value,"profile");
	const char*type=view_string(msg->value,"type");
	const void*data=ipcbus_view_blob(ipcbus_view_get(msg->value,"value"),
		NULL);
	size_t length=0;
	int64_t expected;
	bool persist=view_bool(msg->value,"persist",true);
	cJSON*reply;
	int r;
	(void)w;
	if(!id||!netd_profile_find(n,id))return wifi_error(call,ENOENT,"profile");
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"expected_revision"),
		&expected)||expected<1||(uint64_t)expected!=n->config_revision)
		return wifi_error(call,ESTALE,"revision");
	if(!data)data=ipcbus_view_string(ipcbus_view_get(msg->value,"value"),
		&length);
	else ipcbus_view_blob(ipcbus_view_get(msg->value,"value"),&length);
	if(!data||!length||length>NETD_WIFI_CREDENTIAL_MAX)
		return wifi_error(call,EINVAL,"credential");
	if(strcmp(type?type:"","passphrase")&&strcmp(type?type:"","pmk"))
		return wifi_error(call,EINVAL,"credential type");
	if(!strcmp(type,"pmk")&&length!=32)
		return wifi_error(call,EINVAL,"pmk length");
	if((r=netd_secret_save(n,id,type,data,length,persist)))
		return wifi_error(call,r,"credential store");
	if(!(reply=cJSON_CreateObject()))return wifi_error(call,ENOMEM,"credential");
	cJSON_AddNumberToObject(reply,"revision",(double)n->config_revision);
	cJSON_AddBoolToObject(reply,"saved",persist);
	r=netd_call_reply(call,reply);
	cJSON_Delete(reply);
	return r;
}

static int wifi_set_blocked(netd*n,netd_wifi*w,ipcbus_call*call,
	const ipcbus_message*msg){
	bool blocked;
	char operation[NETD_PATH_MAX];
	cJSON*reply;
	int r;
	if(!ipcbus_view_bool(ipcbus_view_get(msg->value,"blocked"),&blocked))
		return wifi_error(call,EINVAL,"blocked");
	r=wifi_rfkill_set(n,w,blocked);
	if(r)return wifi_error(call,r,"rfkill");
	/* Read back the accepted kernel state before publishing it to clients. */
	r=wifi_rfkill_read(n,w);
	if(r<0)return wifi_error(call,-r,"rfkill state");
	if(r>0&&(r=wifi_publish_state(n,w,"state-changed")))
		return wifi_error(call,r,"rfkill state");
	if((r=netd_operation_action(n,"wifi-block",w->id,"done",operation,
		sizeof(operation))))return wifi_error(call,r,"rfkill");
	if(!(reply=cJSON_CreateObject()))return wifi_error(call,ENOMEM,"rfkill");
	cJSON_AddStringToObject(reply,"operation",operation);
	r=netd_call_reply(call,reply);
	cJSON_Delete(reply);
	return r;
}

int netd_wifi_method(netd*n,netd_wifi*w,const char*name,ipcbus_call*call,
	const ipcbus_message*msg){
	ipcbus_result answer={0};
	int r;
	if(!w||!w->present)return wifi_error(call,ENOENT,"radio");
	if(!netd_admin(msg))return wifi_error(call,EACCES,"network administration required");
	if(!strcmp(name,"ScanResults")){
		if(ipcbus_call_method(n->bus,w->path,"ScanResults",NULL,&answer)<0)
			return wifi_error(call,errno,"scan results");
		if(answer.status<0){
			r=-answer.status;ipcbus_result_release(n->bus,&answer);
			return wifi_error(call,r,"scan results");
		}
		r=netd_call_view(call,answer.value);
		ipcbus_result_release(n->bus,&answer);
		return r;
	}
	if(!strcmp(name,"Scan"))return wifi_scan(n,w,call,msg);
	if(!strcmp(name,"Join"))return netd_wifi_join(n,w,call,msg);
	if(!strcmp(name,"Connect"))return wifi_connect(n,w,call,msg);
	if(!strcmp(name,"Disconnect"))return wifi_disconnect(n,w,call);
	if(!strcmp(name,"Forget"))return wifi_forget(n,w,call,msg);
	if(!strcmp(name,"SetCredential"))return wifi_set_credential(n,w,call,msg);
	if(!strcmp(name,"SetBlocked"))return wifi_set_blocked(n,w,call,msg);
	return wifi_error(call,EOPNOTSUPP,"wifi method");
}

#define WIFI_METHOD(_name) \
static int wifi_method_##_name(int bus,ipcbus_call*call, \
	const ipcbus_message*msg,void*data){ \
	netd_wifi*w=data; \
	(void)bus; \
	return netd_wifi_method(w->netd,w,#_name,call,msg); \
}
WIFI_METHOD(Scan)
WIFI_METHOD(ScanResults)
WIFI_METHOD(Join)
WIFI_METHOD(Connect)
WIFI_METHOD(Disconnect)
WIFI_METHOD(Forget)
WIFI_METHOD(SetCredential)
WIFI_METHOD(SetBlocked)
