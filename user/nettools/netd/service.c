/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

static bool serves_dhcp(netd*n,const char*id){
	const cJSON*servers=cJSON_GetObjectItemCaseSensitive(n->config,"dhcp_servers");
	netd_link*link=netd_link_find(n,id);
	if(!link)return false;
	for(const cJSON*item=servers?servers->child:NULL;item;item=item->next)
		if(net_json_bool(item,"enabled",true)&&
		   netd_link_resolve(n,net_json_string(item,"interface",NULL))==link)return true;
	return false;
}

/* Our own server would answer a client on the link it serves. */
bool netd_connection_dhcp(netd*n,netd_connection*connection){
	netd_profile*profile=netd_profile_find(n,connection->profile);
	cJSON*network=profile?cJSON_GetObjectItemCaseSensitive(profile->value,
		"network"):NULL;
	return network&&net_json_bool(network,"dhcp",false)&&!serves_dhcp(n,connection->link);
}

static bool lease_v4(const char*text,uint32_t*out){
	struct in_addr address;
	if(!text||inet_pton(AF_INET,text,&address)!=1)return false;
	if(!net_ipv4_unicast(ntohl(address.s_addr)))return false;
	if(out)*out=ntohl(address.s_addr);
	return true;
}

static bool lease_route_destination(const char*text){
	struct in_addr address;
	char buffer[INET_ADDRSTRLEN];
	const char*slash;
	char*end;
	size_t length;
	unsigned long prefix;
	uint32_t host,mask;
	if(!text)return false;
	slash=strchr(text,'/');
	if(!slash||!slash[1])return false;
	length=(size_t)(slash-text);
	if(!length||length>=sizeof(buffer))return false;
	memcpy(buffer,text,length);
	buffer[length]=0;
	prefix=strtoul(slash+1,&end,10);
	if(*end||prefix>32)return false;
	if(inet_pton(AF_INET,buffer,&address)!=1)return false;
	host=ntohl(address.s_addr);
	if(!prefix)return !host;
	mask=prefix==32?UINT32_MAX:UINT32_MAX<<(32-prefix);
	if((host&mask)!=host)return false;
	/* A route may start at 0; only loopback and multicast are invalid. */
	if((host>>24)==127||(host>>24)>=224)return false;
	return true;
}

static bool lease_list(const cJSON*array){
	if(!array)return true;
	if(!cJSON_IsArray(array))return false;
	for(const cJSON*item=array->child;item;item=item->next)
		if(!cJSON_IsString(item)||!lease_v4(item->valuestring,NULL))
			return false;
	return true;
}

static bool lease_routes(const cJSON*array){
	if(!array)return true;
	if(!cJSON_IsArray(array))return false;
	for(const cJSON*item=array->child;item;item=item->next){
		const cJSON*gateway;
		if(!cJSON_IsObject(item)||!lease_route_destination(
		   net_json_string(item,"destination",NULL)))return false;
		gateway=cJSON_GetObjectItemCaseSensitive(item,"gateway");
		if(gateway&&(!cJSON_IsString(gateway)||
		   !lease_v4(gateway->valuestring,NULL)))return false;
	}
	return true;
}

bool netd_lease_valid(const cJSON*lease){
	const cJSON*server;
	const char*address;
	uint32_t raw;
	int prefix;
	if(!cJSON_IsObject(lease))return false;
	address=net_json_string(lease,"address",NULL);
	if(!lease_v4(address,&raw))return false;
	prefix=net_json_int(lease,"prefix",-1,1,32);
	if(prefix<0||!net_ipv4_usable(raw,(unsigned)prefix))return false;
	server=cJSON_GetObjectItemCaseSensitive(lease,"server");
	if(server&&(!cJSON_IsString(server)||
	   !lease_v4(server->valuestring,NULL)))return false;
	if(!lease_list(cJSON_GetObjectItemCaseSensitive(lease,"routers"))||
	   !lease_list(cJSON_GetObjectItemCaseSensitive(lease,"dns"))||
	   !lease_list(cJSON_GetObjectItemCaseSensitive(lease,"ntp"))||
	   !lease_routes(cJSON_GetObjectItemCaseSensitive(lease,"routes")))
		return false;
	return true;
}

typedef struct service_ping{
	netd*n;
	netd_service*service;
	const char*name;
	const char*path;
	bool periodic;
	unsigned generation;
}service_ping;

static void service_ping_apply(netd_service*service,const char*name,int r,
	pid_t pid){
	if(r){
		if(service->available)
			snprintf(service->last_error,sizeof(service->last_error),
				"%s unavailable: %s",name,strerror(r));
		service->available=false;
		service->ready=false;
		service->configured=false;
		return;
	}
	if(!service->available||service->pid!=pid){
		service->available=true;
		service->ready=false;
		service->configured=false;
		service->pid=pid;
		service->last_error[0]=0;
	}
}

void netd_service_ping_update(netd*n,netd_service*service,const char*name,
	int error,pid_t pid){
	bool restarted=!error&&service->available&&service->pid!=pid;
	if(!strcmp(name,"dhcpd")&&(error||restarted))
		for(size_t i=0;i<n->nconnections;i++){
			netd_connection*c=&n->connections[i];
			if(c->renew_pending)
				(void)netd_operation_finish(n,c,"failed",
					error?strerror(error):"dhcpd restarted");
		}
	service_ping_apply(service,name,error,pid);
}

static void service_ping_start(netd*n,netd_service*service,const char*name,
	const char*path,bool periodic,unsigned generation);
static void netd_service_modem_ping(netd*n);

static void service_ping_done(int bus,int async,const ipcbus_message*msg,
	void*userdata){
	service_ping*ping=userdata;
	netd_service*service=ping->service;
	netd*n=ping->n;
	bool periodic=ping->periodic;
	unsigned generation=ping->generation;
	int64_t pid=0;
	int r;
	(void)bus;(void)async;
	r=msg->error?msg->error:msg->status<0?-msg->status:0;
	if(!r&&(!ipcbus_view_int(ipcbus_view_get(msg->value,"pid"),&pid)||
	   pid<=0||pid>INT_MAX))r=EPROTO;
	service->ping_pending=false;
	if(periodic){
		service->ping_due_ms=net_now_ms()+(r?2000U:1000U);
		netd_service_ping_update(n,service,ping->name,r,r?0:(pid_t)pid);
	}else{
		if(generation==n->modem_generation)
			netd_service_ping_update(n,service,ping->name,r,
				r?0:(pid_t)pid);
	}
	free(ping);
	if(!periodic&&n->modem_ping_again){
		n->modem_ping_again=false;
		netd_service_modem_ping(n);
	}
}

static void service_ping_start(netd*n,netd_service*service,const char*name,
	const char*path,bool periodic,unsigned generation){
	service_ping*ping;
	if(!(ping=malloc(sizeof(*ping))))return;
	*ping=(service_ping){.n=n,.service=service,.name=name,.path=path,
		.periodic=periodic,.generation=generation};
	service->ping_pending=true;
	if(ipcbus_call_method_async(n->bus,path,"Ping",NULL,500,
	   service_ping_done,ping)<0){
		int error=errno;
		service->ping_pending=false;
		service->ping_due_ms=periodic?net_now_ms()+2000U:0;
		netd_service_ping_update(n,service,name,error,0);
		free(ping);
	}
}

static void netd_service_modem_ping(netd*n){
	netd_service*service=&n->modemd;
	if(service->ping_pending){
		n->modem_ping_again=true;
		return;
	}
	service_ping_start(n,service,"modemd",NETD_BUS_PATH "/Modem/Control",
		false,n->modem_generation);
}

static void modem_event(int bus,int sub,const ipcbus_message*msg,void*data){
	netd*n=data;
	(void)bus;(void)sub;
	switch(msg->type){
	case IPCBUS_MSG_UP:
		n->modem_generation++;
		if(!n->modem_generation)n->modem_generation=1;
		if(n->modemd.ping_pending)n->modem_ping_again=true;
		else netd_service_modem_ping(n);
		break;
	case IPCBUS_MSG_HANGUP:
	case IPCBUS_MSG_LOST:
		n->modem_generation++;
		if(!n->modem_generation)n->modem_generation=1;
		n->modem_ping_again=false;
		netd_service_ping_update(n,&n->modemd,"modemd",ENOENT,0);
		break;
	default:
		break;
	}
}

int netd_service_watch_modem(netd*n){
	if(!n||n->bus<0)return EINVAL;
	if(n->modemd_watch>=0)return 0;
	n->modemd_watch=ipcbus_watch_method(n->bus,
		NETD_BUS_PATH "/Modem/Control","Ping",modem_event,n);
	return n->modemd_watch<0?errno:0;
}

#ifdef CONFIG_SELFTEST
int netd_test_service_ping(netd*n,const ipcbus_message*msg){
	service_ping*ping=malloc(sizeof(*ping));
	if(!ping)return ENOMEM;
	*ping=(service_ping){.n=n,.service=&n->dhcpd,.name="dhcpd",
		.periodic=true};
	service_ping_done(n->bus,0,msg,ping);
	return 0;
}
#endif

int netd_service_refresh(netd*n){
	static struct{
		const char*path;
		netd_service*service;
		const char*name;
	}services[]={
		{NETD_BUS_PATH "/Dhcp/Control",NULL,"dhcpd"},
		{NETD_BUS_PATH "/Dns/Control",NULL,"dnsd"},
	};
	services[0].service=&n->dhcpd;
	services[1].service=&n->dnsd;
	for(size_t i=0;i<ARRAY_SIZE(services);i++){
		netd_service*service=services[i].service;
		if(service->ping_pending||net_now_ms()<service->ping_due_ms)continue;
		service_ping_start(n,service,services[i].name,services[i].path,true,0);
	}
	return 0;
}

int netd_service_poll(netd*n){
	int r=0;
	(void)netd_service_refresh(n);
	if(n->dhcpd.available&&!n->dhcpd.configured){
		int error=netd_dhcp_configure(n);
		if(error){
			snprintf(n->dhcpd.last_error,sizeof(n->dhcpd.last_error),
				"configure: %s",strerror(error));
			n->dhcpd.ready=false;
		}else{
			n->dhcpd.configured=true;
			n->dhcpd.ready=true;
			n->dhcpd.last_error[0]=0;
		}
	}
	if(n->dnsd.available&&!n->dnsd.configured){
		int error=netd_dns_configure(n);
		if(error){
			snprintf(n->dnsd.last_error,sizeof(n->dnsd.last_error),
				"configure: %s",strerror(error));
			n->dnsd.ready=false;
		}else{
			n->dnsd.configured=true;
			n->dnsd.ready=true;
			n->dnsd.last_error[0]=0;
		}
	}
	return r;
}

static uint64_t lease_expiry(const cJSON*lease){
	if(net_json_bool(lease,"infinite",false))return UINT64_MAX;
	return (uint64_t)MAX(net_json_i64(lease,"expire_ms",0,0,INT64_MAX),0);
}

static void configure_args(netd*n,ipcbus_writer*w,const char*entry){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"config_generation");ipcbus_write_int(w,n->generation);
	if(entry){
		ipcbus_write_key(w,entry);
	}
}

int netd_dhcp_configure(netd*n){
	ipcbus_writer w;
	int r;
	if(!n->dhcpd.available)return 0;
	ipcbus_writer_init(&w,NULL,0);
	configure_args(n,&w,NULL);
	ipcbus_write_key(&w,"clients");ipcbus_write_array_begin(&w);
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		netd_profile*p=netd_profile_find(n,c->profile);
		netd_link*link=netd_link_find(n,c->link);
		cJSON*network=p?cJSON_GetObjectItemCaseSensitive(p->value,"network"):NULL;
		if(!link||!network||!netd_connection_dhcp(n,c))continue;
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"link");ipcbus_write_string(&w,c->link);
		ipcbus_write_key(&w,"kernel");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"ifindex");ipcbus_write_int(&w,link->kernel.ifindex);
		ipcbus_write_key(&w,"incarnation");ipcbus_write_int(&w,
			link->kernel.incarnation);
		ipcbus_write_map_end(&w);
		ipcbus_write_key(&w,"hardware");ipcbus_write_blob(&w,link->hardware,
			link->hardware_len);
		ipcbus_write_key(&w,"mtu");ipcbus_write_int(&w,link->mtu);
		ipcbus_write_key(&w,"timeout_ms");ipcbus_write_int(&w,
			net_json_int(cJSON_GetObjectItemCaseSensitive(network,"dhcp_client"),
				"timeout_ms",45000,1000,300000));
		ipcbus_write_key(&w,"config_generation");ipcbus_write_int(&w,
			n->generation);
		/* A stopped connection must not rename the client of its successor. */
		if(c->dhcp_started){
			ipcbus_write_key(&w,"client_generation");
			ipcbus_write_int(&w,c->dhcp_generation);
		}
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"servers");ipcbus_write_array_begin(&w);
	(void)netd_dhcp_server_write(n,&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=net_bus_call_writer(n->bus,NETD_BUS_PATH"/Dhcp/Control","Configure",&w,
		NULL);
	if(!r){
		n->dhcpd.config_generation=n->generation;
		n->dhcpd.configured=true;
		n->tether_dhcp_revision=n->config_revision;
	}
	return r;
}

int netd_dhcp_start_client(netd*n,netd_connection*connection){
	ipcbus_writer w;
	netd_link*link=netd_link_find(n,connection->link);
	netd_profile*p=netd_profile_find(n,connection->profile);
	cJSON*network=p?cJSON_GetObjectItemCaseSensitive(p->value,"network"):NULL;
	int r;
	if(!n->dhcpd.available)return EAGAIN;
	if(!link||!network)return ENODEV;
	/*
	 * Chosen here rather than returned, so events that overtake the reply
	 * already match; seeded from the clock to stay unique across restarts.
	 */
	n->last_dhcp_generation=MAX(n->last_dhcp_generation+1,net_now_ms());
	connection->dhcp_generation=n->last_dhcp_generation;
	ipcbus_writer_init(&w,NULL,0);
	configure_args(n,&w,"client");
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"link");ipcbus_write_string(&w,connection->link);
	ipcbus_write_key(&w,"kernel");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ifindex");ipcbus_write_int(&w,link->kernel.ifindex);
	ipcbus_write_key(&w,"incarnation");ipcbus_write_int(&w,link->kernel.incarnation);
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"hardware");ipcbus_write_blob(&w,link->hardware,
		link->hardware_len);
	ipcbus_write_key(&w,"mtu");ipcbus_write_int(&w,link->mtu);
	ipcbus_write_key(&w,"timeout_ms");ipcbus_write_int(&w,
		net_json_int(cJSON_GetObjectItemCaseSensitive(network,"dhcp_client"),
			"timeout_ms",45000,1000,300000));
	ipcbus_write_key(&w,"config_generation");ipcbus_write_int(&w,n->generation);
	ipcbus_write_key(&w,"client_generation");
	ipcbus_write_int(&w,connection->dhcp_generation);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	r=net_bus_call_writer(n->bus,NETD_BUS_PATH"/Dhcp/Control","StartClient",&w,
		NULL);
	return r;
}

int netd_dhcp_stop_client(netd*n,netd_connection*connection,bool release){
	ipcbus_value*args=ipcbus_value_map();
	int r;
	if(!n->dhcpd.available)return 0;
	if(!args)return ENOMEM;
	ipcbus_value_set(args,"link",ipcbus_value_string(connection->link));
	ipcbus_value_set(args,"release",ipcbus_value_bool(release));
	r=net_bus_call(n->bus,NETD_BUS_PATH"/Dhcp/Control","StopClient",args,NULL);
	ipcbus_value_free(args);
	return r;
}

int netd_dhcp_renew_client(netd*n,netd_connection*connection){
	ipcbus_value*args=ipcbus_value_map();
	int r;
	if(!n->dhcpd.available)return EAGAIN;
	if(!args)return ENOMEM;
	ipcbus_value_set(args,"link",ipcbus_value_string(connection->link));
	r=net_bus_call(n->bus,NETD_BUS_PATH"/Dhcp/Control","RenewClient",args,NULL);
	ipcbus_value_free(args);
	return r;
}

int netd_connection_renew(netd*n,netd_connection*c,char*operation,
	size_t size){
	int r;
	if(!c->dhcp_started)return EOPNOTSUPP;
	if(c->renew_pending)return EBUSY;
	if((r=netd_operation(n,c->id,"running",operation,size)))return r;
	strlcpy(c->operation,operation,sizeof(c->operation));
	c->renew_pending=true;
	r=netd_dhcp_renew_client(n,c);
	if(r)(void)netd_operation_finish(n,c,"failed",strerror(r));
	return r;
}

static int apply_result(netd*n,netd_connection*c,int64_t lease_id,
	bool accepted,const char*message){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"link");
	ipcbus_write_string(&w,c->link);
	ipcbus_write_key(&w,"lease_id");
	ipcbus_write_int(&w,lease_id);
	ipcbus_write_key(&w,"accepted");
	ipcbus_write_bool(&w,accepted);
	if(!accepted){
		ipcbus_write_key(&w,"error");
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"code");ipcbus_write_int(&w,EIO);
		ipcbus_write_key(&w,"name");ipcbus_write_string(&w,"Failed");
		ipcbus_write_key(&w,"message");
		ipcbus_write_string(&w,message?:"apply failed");
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	r=net_bus_call_writer(n->bus,NETD_BUS_PATH"/Dhcp/Control",
		"ApplyResult",&w,NULL);
	return r;
}

static int apply_dhcp_state(netd*n,netd_connection*c,int64_t event_id,
	bool acknowledge){
	char path[NETD_PATH_MAX];
	ipcbus_result result={0};
	cJSON*state=NULL,*lease=NULL,*old=NULL;
	netd_link*link;
	char old_state[24],old_stage[24],old_reason[64];
	uint64_t old_expire=c->lease_expire_ms;
	uint64_t old_acquired=c->lease_acquired_ms;
	uint64_t old_applied_hash=c->lease_applied_hash;
	uint32_t old_applied_id=c->lease_applied_id;
	bool old_applied_flag=c->kernel_applied;
	int64_t id;
	int r;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Dhcp/Clients/%s",c->link);
	if(ipcbus_read_property(n->bus,path,"State",&result)<0){
		r=errno;goto done;
	}
	if(result.status<0){r=-result.status;goto done;}
	if(net_bus_to_json(result.value,&state)){r=ENOMEM;goto done;}
	lease=cJSON_GetObjectItemCaseSensitive(state,"lease");
	if(!netd_connection_dhcp(n,c)||!netd_lease_valid(lease)||
	   net_json_i64(lease,"id",0,1,INT64_MAX)!=event_id){
		r=EINVAL;goto done;
	}
	id=net_json_i64(lease,"id",0,1,INT64_MAX);
	/* Lease events can arrive before a pending carrier snapshot. */
	link=netd_link_find(n,c->link);
	if(!link||!link->present){r=ENODEV;goto reply;}
	if((r=netd_link_refresh_carrier(n,link)))goto reply;
	if(!link->carrier){
		r=netd_dhcp_link_down(n,c);
		if(!r)r=ENETDOWN;
		goto reply;
	}
	old=cJSON_Duplicate(c->lease,1);
	strlcpy(old_state,c->state,sizeof(old_state));
	strlcpy(old_stage,c->stage,sizeof(old_stage));
	strlcpy(old_reason,c->reason,sizeof(old_reason));
	cJSON_Delete(c->lease);
	c->lease=cJSON_Duplicate(lease,1);
	if(!c->lease){c->lease=old;old=NULL;r=ENOMEM;goto done;}
	c->lease_expire_ms=lease_expiry(c->lease);
	r=netd_apply_connection(n,c,true);
	if(r){
		cJSON_Delete(c->lease);
		c->lease=old;old=NULL;
		c->lease_expire_ms=old_expire;
		c->lease_acquired_ms=old_acquired;
		c->lease_applied_id=old_applied_id;
		c->lease_applied_hash=old_applied_hash;
		c->kernel_applied=old_applied_flag;
		strlcpy(c->state,old_state,sizeof(c->state));
		strlcpy(c->stage,old_stage,sizeof(c->stage));
		strlcpy(c->reason,old_reason,sizeof(c->reason));
	}
reply:
	if(acknowledge)apply_result(n,c,id,!r,r?strerror(r):NULL);
done:
	if(r&&c->renew_pending)
		(void)netd_operation_finish(n,c,"failed",strerror(r));
	cJSON_Delete(old);
	cJSON_Delete(state);
	ipcbus_result_release(n->bus,&result);
	return r;
}

int netd_dhcp_handle_event(netd*n,int bus,ipcbus_view event){
	const char*kind=ipcbus_view_string(ipcbus_view_get(event,"kind"),NULL);
	const char*link=ipcbus_view_string(ipcbus_view_get(event,"link"),NULL);
	netd_connection*c=link?netd_connection_by_link(n,link):NULL;
	int64_t lease_id,generation;
	(void)bus;
	if(!kind||!c)return 0;
	if(!ipcbus_view_int(ipcbus_view_get(event,"client_generation"),&generation))
		generation=0;
	if(!ipcbus_view_int(ipcbus_view_get(event,"lease_id"),&lease_id)||
	   lease_id<=0)lease_id=0;
	if(!strcmp(kind,"lease-offered")||!strcmp(kind,"bound")||
	   !strcmp(kind,"renewed")||!strcmp(kind,"rebound")){
		if(lease_id)apply_dhcp_state(n,c,lease_id,
			!strcmp(kind,"lease-offered"));
	}else if(!strcmp(kind,"expired")||!strcmp(kind,"nak")||
		!strcmp(kind,"error")){
		/* A late event from a replaced client must not undo a static setup. */
		if(!c->dhcp_started||(uint64_t)generation!=c->dhcp_generation)return 0;
		if(c->renew_pending)
			(void)netd_operation_finish(n,c,"failed",kind);
		netd_withdraw_connection(n,c);
		c->kernel_applied=false;
		c->dhcp_started=false;
		cJSON_Delete(c->lease);c->lease=NULL;c->lease_expire_ms=0;
		strlcpy(c->state,"failed",sizeof(c->state));
		strlcpy(c->reason,kind,sizeof(c->reason));
		netd_reconcile(n);
	}
	return 0;
}

static void dhcp_event(int bus,int sub,const ipcbus_message*msg,void*data){
	netd*n=data;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_LOST||msg->type==IPCBUS_MSG_HANGUP){
		n->dhcp_sub=-1;
	}else if(msg->type==IPCBUS_MSG_EVENT){
		netd_dhcp_handle_event(n,msg->bus,msg->value);
	}
}

int netd_subscribe_dhcp(netd*n){
	if(n->dhcp_sub>=0||!n->dhcpd.available)return 0;
	n->dhcp_sub=ipcbus_subscribe(n->bus,NETD_BUS_PATH"/Dhcp","Events",
		dhcp_event,n);
	return n->dhcp_sub<0?(errno==ENOENT?0:errno):0;
}
