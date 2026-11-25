// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<string.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

static void write_link(ipcbus_writer*w,const char*key,const netd_link*link){
	ipcbus_write_key(w,key);ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"kernel");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ifindex");ipcbus_write_int(w,link->kernel.ifindex);
	ipcbus_write_key(w,"incarnation");ipcbus_write_int(w,link->kernel.incarnation);
	ipcbus_write_map_end(w);
	ipcbus_write_map_end(w);
}

static int set_masquerade(netd*n,const netd_link*lan,const netd_link*wan,const char*gateway){
	ipcbus_writer w;
	int r;
	if(!n->owner_id[0])return EAGAIN;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"owner");ipcbus_write_string(&w,n->owner_id);
	ipcbus_write_key(&w,"enable");ipcbus_write_bool(&w,lan!=NULL);
	if(lan){
		write_link(&w,"downstream",lan);
		write_link(&w,"upstream",wan);
		ipcbus_write_key(&w,"gateway");ipcbus_write_string(&w,gateway);
	}
	ipcbus_write_map_end(&w);
	r=net_bus_call_writer(n->bus,NETD_KERNEL_BUS,"SetMasquerade",&w,NULL);
	ipcbus_writer_fini(&w);
	return r;
}

static const netd_link*find_link(netd*n,const char*name){
	if(name)for(size_t i=0;i<n->nlinks;i++)
		if(n->links[i].present&&!strcmp(n->links[i].name,name))
			return &n->links[i];
	return NULL;
}

static bool server_running(netd*n,const char*id,const netd_link*lan){
	char path[NETD_PATH_MAX];
	ipcbus_result result={0};
	bool running=false;
	if(!id)return false;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Dhcp/Servers/%s",id);
	if(ipcbus_read_property(n->bus,path,"State",&result)<0)return false;
	if(!result.status){
		const char*link=ipcbus_view_string(ipcbus_view_get(result.value,"link"),NULL);
		if(link&&!strcmp(link,lan->id))
			(void)ipcbus_view_bool(ipcbus_view_get(result.value,"running"),&running);
	}
	ipcbus_result_release(n->bus,&result);
	return running;
}

void netd_tether_reconcile(netd*n){
	const cJSON*servers=cJSON_GetObjectItemCaseSensitive(n->config,"dhcp_servers");
	const cJSON*server=NULL;
	const char*uplink=NULL;
	int r=0;
	for(const cJSON*item=servers?servers->child:NULL;item;item=item->next){
		uplink=net_json_string(item,"uplink",NULL);
		if(uplink&&net_json_bool(item,"enabled",true)){
			server=item;
			break;
		}
	}
	if(server&&n->dhcpd.ready&&n->dhcpd.available){
		const netd_link*lan=find_link(n,net_json_string(server,"interface",NULL));
		const netd_link*wan=find_link(n,uplink);
		const char*id=net_json_string(server,"id","");
		if(!lan||!wan||!lan->admin_up||!wan->admin_up||!wan->carrier||!lan->carrier)
			r=ENETDOWN;
		else{
			int64_t now=net_now_ms();
			bool running=n->tether_dhcp_revision==n->config_revision&&server_running(n,id,lan);
			if(!running&&now>=n->tether_retry_ms){
				n->tether_retry_ms=now+2000;
				if(!(r=netd_dhcp_configure(n)))running=server_running(n,id,lan);
			}
			if(!r)r=running?set_masquerade(n,lan,wan,
				net_json_string(server,"address",NULL)):EAGAIN;
		}
		if(!r){
			strlcpy(n->tether_id,id,sizeof(n->tether_id));
			n->tether_error=0;
			return;
		}
	}else if(server)r=EAGAIN;
	if(n->tether_id[0]){
		int stopped=set_masquerade(n,NULL,NULL,NULL);
		if(stopped){n->tether_error=stopped;return;}
		n->tether_id[0]=0;
	}
	n->tether_error=r;
}
