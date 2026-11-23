/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"../nettools.h"
#include"netd.h"

/* Join from an interactive client. Profiles and secrets share its lifetime. */
int netd_wifi_join(netd*n,netd_wifi*w,ipcbus_call*call,const ipcbus_message*msg){
	ipcbus_view req=msg->value,credential=ipcbus_view_get(req,"credential");
	size_t slen=0,clen=0;
	const uint8_t*ssid=ipcbus_view_blob(ipcbus_view_get(req,"ssid"),&slen);
	const char*security=ipcbus_view_string(ipcbus_view_get(req,"security"),NULL);
	const void*bytes=ipcbus_view_blob(ipcbus_view_get(credential,"value"),&clen);
	const char*type=ipcbus_view_string(ipcbus_view_get(credential,"type"),NULL);
	netd_link*link=netd_link_find(n,w->link);
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"network administration required");
	if(!link||!link->present||!w->present)return netd_call_error(call,ENODEV,"link unavailable");
	if(netd_wifi_blocked(n,w))return netd_call_error(call,EACCES,"radio blocked");
	if(!ssid||!slen||slen>NETD_WIFI_SSID_MAX||!security)return netd_call_error(call,EINVAL,"network name");
	bool supported=false,open=!strcmp(security,"open");
	for(size_t i=0;i<w->nsecurity;i++)if(!strcmp(w->security[i],security))supported=true;
	if(!supported)return netd_call_error(call,EOPNOTSUPP,"security type");
	if(open){
		if(credential.at)return netd_call_error(call,EINVAL,"unexpected credential");
	}else{
		if(!bytes||!clen||clen>NETD_WIFI_CREDENTIAL_MAX||!type)
			return netd_call_error(call,EINVAL,"credential missing");
		if(!strcmp(type,"pmk")){
			if(clen!=32||!strcmp(security,"sae"))return netd_call_error(call,EINVAL,"invalid key");
		}else if(strcmp(type,"passphrase")||(strcmp(security,"sae")&&(clen<8||clen>63)))
			return netd_call_error(call,EINVAL,"invalid passphrase");
	}
	if(netd_connection_by_link(n,w->link))return netd_call_error(call,EBUSY,"disconnect the active connection first");
	char*hex=net_hex_encode(ssid,slen);
	if(!hex)return netd_call_error(call,ENOMEM,"profile");
	cJSON*profile=cJSON_CreateObject();
	char id[NETD_ID_MAX],operation[NETD_PATH_MAX],reason[96]="";
	unsigned owner=0;
	int r=netd_owner_get(n,msg->bus,msg->tgid,&owner);
	snprintf(id,sizeof(id),"join%08x",++n->next_operation);
	if(!r&&netd_profile_find(n,id))r=EEXIST;
	cJSON*network=profile?cJSON_AddObjectToObject(profile,"network"):NULL;
	cJSON*wifi=profile?cJSON_AddObjectToObject(profile,"wifi"):NULL;
	cJSON*match=profile?cJSON_AddObjectToObject(profile,"match"):NULL;
	if(!r&&(!network||!wifi||!match||!cJSON_AddStringToObject(profile,"id",id)||
	   !cJSON_AddStringToObject(profile,"name",hex)||!cJSON_AddStringToObject(profile,"type","wifi")||
	   !cJSON_AddBoolToObject(profile,"autoconnect",false)||!cJSON_AddStringToObject(match,"kind","wifi")||
	   !cJSON_AddStringToObject(network,"interface",w->ifname)||!cJSON_AddBoolToObject(network,"up",true)||
	   !cJSON_AddBoolToObject(network,"dhcp",true)||!cJSON_AddArrayToObject(network,"addresses")||
	   !cJSON_AddArrayToObject(network,"routes")||!cJSON_AddStringToObject(wifi,"ssid_hex",hex)||
	   !cJSON_AddStringToObject(wifi,"security",security)))r=ENOMEM;
	free(hex);
	if(!r)r=netd_profile_add(n,profile,false,n->config_revision,NULL,reason,sizeof(reason));
	cJSON_Delete(profile);
	if(r)return netd_call_error(call,r,"could not create network profile");
	r=netd_profile_own(n,id,owner);
	if(!r&&!open)r=netd_secret_save(n,id,type,bytes,clen,false);
	netd_profile*p=netd_profile_find(n,id);
	if(!r)r=p?netd_start_connection(n,p,link,false,operation,sizeof(operation)):ENOENT;
	if(r){
		(void)netd_profile_delete(n,id,n->config_revision,true,false,reason,sizeof(reason));
		(void)netd_secret_remove(n,id);
		return netd_call_error(call,r,"could not start connection");
	}
	(void)netd_reconcile(n);
	return 0;
}
