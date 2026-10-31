/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/random.h>
#include<sys/wait.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

typedef struct netd_child_desc{
	const char*name;
	const char*path;
	const char*control;
	uid_t uid;
}netd_child_desc;

static const netd_child_desc child_desc[NETD_CHILD_COUNT]={
	[NETD_CHILD_DHCPD]={"dhcpd",NETD_BUS_PATH "/Children/dhcpd",
		NETD_BUS_PATH "/Dhcp/Control",NETD_DHCP_UID},
	[NETD_CHILD_DNSD]={"dnsd",NETD_BUS_PATH "/Children/dnsd",
		NETD_BUS_PATH "/Dns/Control",NETD_DNS_UID},
};

static netd_child*child_of(netd*n,unsigned index){
	return &n->children[index];
}

static const netd_child_desc*child_info(const netd_child*child){
	return &child_desc[child->index];
}

bool netd_connection_dhcp(netd*n,netd_connection*connection){
	netd_profile*profile=netd_profile_find(n,connection->profile);
	cJSON*network=profile?cJSON_GetObjectItemCaseSensitive(profile->value,
		"network"):NULL;
	return network&&net_json_bool(network,"dhcp",false);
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

static int child_reply(ipcbus_call*call,const cJSON*value){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=net_json_write(&w,value);
	if(!r)r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return r<0?-errno:r;
}

static int publish_child(netd*n,unsigned index){
	netd_child*child=child_of(n,index);
	cJSON*state=cJSON_CreateObject();
	if(!state)return ENOMEM;
	cJSON_AddStringToObject(state,"kind",child_desc[index].name);
	if(child->pid>0)cJSON_AddNumberToObject(state,"pid",child->pid);
	cJSON_AddNumberToObject(state,"child_generation",(double)child->generation);
	cJSON_AddStringToObject(state,"state",child->state);
	cJSON_AddNumberToObject(state,"restart_count",child->restart_count);
	if(child->last_exit>=0)cJSON_AddNumberToObject(state,"last_exit",child->last_exit);
	if(child->last_signal)cJSON_AddNumberToObject(state,"last_signal",child->last_signal);
	cJSON*error=cJSON_CreateObject();
	if(error){
		cJSON_AddNumberToObject(error,"code",child->last_error[0]?EIO:0);
		cJSON_AddStringToObject(error,"name",child->last_error[0]?"Failed":"None");
		cJSON_AddStringToObject(error,"message",child->last_error);
		cJSON_AddItemToObject(state,"last_error",error);
	}
	if(child->state_prop>=0){
		ipcbus_writer w;int r;
		ipcbus_writer_init(&w,NULL,0);net_json_write(&w,state);
		r=ipcbus_property_set_writer(child->state_prop,&w);
		ipcbus_writer_fini(&w);
		(void)r;
	}
	cJSON_Delete(state);
	return 0;
}

static int child_hello(netd_child*child,ipcbus_call*call,
	const ipcbus_message*msg){
	netd*n=child->netd;
	const netd_child_desc*info=child_info(child);
	ipcbus_view value=msg->value;
	const char*epoch=ipcbus_view_string(ipcbus_view_get(value,"epoch"),NULL);
	int64_t generation,version=0;
	cJSON*reply;
	if(!child->pid||!epoch||strcmp(epoch,child->epoch)||
	   !ipcbus_view_int(ipcbus_view_get(value,"child_generation"),&generation)||
	   (uint64_t)generation!=child->generation||
	   !ipcbus_view_int(ipcbus_view_get(value,"version"),&version)||version!=1)
		return netd_call_error(call,ESTALE,"child hello mismatch");
	if(msg->uid!=info->uid||msg->tgid!=child->pid)
		return netd_call_error(call,EACCES,"child identity mismatch");
	if(child->bus&&child->bus!=msg->bus)
		return netd_call_error(call,EACCES,"child bus mismatch");
	child->bus=msg->bus;
	strlcpy(child->state,"registered",sizeof(child->state));
	publish_child(n,child->index);
	reply=cJSON_CreateObject();
	if(!reply)return netd_call_error(call,ENOMEM,"child hello");
	cJSON_AddNumberToObject(reply,"controller_tgid",(double)getpid());
	cJSON_AddNumberToObject(reply,"controller_bus",(double)ipcbus_bus_id(n->bus));
	cJSON_AddNumberToObject(reply,"heartbeat_ms",5000);
	{
		int r=child_reply(call,reply);
		cJSON_Delete(reply);
		return r;
	}
}

static bool child_identity(netd_child*child,const ipcbus_message*msg){
	const netd_child_desc*info=child_info(child);
	const char*epoch=ipcbus_view_string(ipcbus_view_get(msg->value,"epoch"),
		NULL);
	int64_t generation;
	return msg->uid==info->uid&&msg->tgid==child->pid&&
		msg->bus==child->bus&&
		epoch&&!strcmp(epoch,child->epoch)&&
		ipcbus_view_int(ipcbus_view_get(msg->value,"child_generation"),
			&generation)&&(uint64_t)generation==child->generation;
}

static bool child_config_generation(netd_child*child,
	const ipcbus_message*msg){
	int64_t generation;
	return ipcbus_view_int(ipcbus_view_get(msg->value,"config_generation"),
		&generation)&&generation>=0&&
		(uint64_t)generation==child->config_generation;
}

static int child_method(netd_child*child,const char*name,ipcbus_call*call,
	const ipcbus_message*msg){
	netd*n=child->netd;
	if(!strcmp(name,"Hello"))return child_hello(child,call,msg);
	if(!child_identity(child,msg))return netd_call_error(call,EACCES,
		"child identity mismatch");
	if(!strcmp(name,"Ready")){
		if(!child_config_generation(child,msg))
			return netd_call_error(call,ESTALE,"child configuration mismatch");
		strlcpy(child->state,"ready",sizeof(child->state));
		child->heartbeat_ms=net_now_ms();
		child->ready_since=net_now_ms();
		child->spawn_deadline=0;
		publish_child(n,child->index);
		if(child->index==NETD_CHILD_DNSD)(void)netd_dns_write(n);
		netd_publish_state(n);
		return child_reply(call,NULL);
	}
	if(!strcmp(name,"Heartbeat")){
		if(!child_config_generation(child,msg))
			return netd_call_error(call,ESTALE,"child configuration mismatch");
		child->heartbeat_ms=net_now_ms();
		return child_reply(call,NULL);
	}
	if(!strcmp(name,"Report")){
		if(child->index!=NETD_CHILD_DHCPD)
			return netd_call_error(call,EOPNOTSUPP,"child method");
		ipcbus_view report=msg->value;
		const char*lm=ipcbus_view_string(ipcbus_view_get(report,"link"),NULL);
		netd_connection*c=lm?netd_connection_by_link(n,lm):NULL;
		if(c&&netd_connection_dhcp(n,c)){
			ipcbus_view lease=ipcbus_view_get(report,"lease");
			if(lease.at){
				cJSON*json=NULL;
				if(!net_bus_to_json(lease,&json)){
					if(netd_lease_valid(json)){
						cJSON_Delete(c->lease);c->lease=json;
						c->lease_expire_ms=(uint64_t)MAX(net_json_i64(
							json,"expire_ms",0,0,INT64_MAX),0);
						netd_reconcile(n);
					}else cJSON_Delete(json);
				}
			}
		}
		return child_reply(call,NULL);
	}
	return netd_call_error(call,EOPNOTSUPP,"child method");
}

#define CHILD_METHOD(_name) \
static int child_method_##_name(int bus,ipcbus_call*call, \
	const ipcbus_message*msg,void*data){ \
	(void)bus; \
	return child_method(data,#_name,call,msg); \
}

CHILD_METHOD(Hello)
CHILD_METHOD(Ready)
CHILD_METHOD(Heartbeat)
CHILD_METHOD(Report)

int netd_supervisor_init(netd*n){
	static const struct{
		const char*name;
		ipcbus_method_cb callback;
	}methods[]={
		{"Hello",child_method_Hello},
		{"Ready",child_method_Ready},
		{"Heartbeat",child_method_Heartbeat},
		{"Report",child_method_Report},
	};
	for(unsigned index=0;index<NETD_CHILD_COUNT;index++){
		netd_child*child=child_of(n,index);
		const netd_child_desc*info=&child_desc[index];
		int*handles[]={&child->hello,&child->ready,&child->heartbeat,
			&child->report};
		child->netd=n;
		child->index=index;
		child->pid=0;
		child->bus=0;
		child->generation=0;
		child->last_exit=-1;
		child->last_signal=-1;
		strlcpy(child->state,"stopped",sizeof(child->state));
		if(ipcbus_set_policy(n->bus,info->path,0,-1)<0)return errno;
		child->state_prop=ipcbus_create_property(n->bus,info->path,"State",
			IPCBUS_PROP_READONLY,NULL,NULL,NULL);
		child->events=ipcbus_create_channel(n->bus,info->path,"Events");
		if(child->state_prop<0||child->events<0)return errno;
		if(ipcbus_chmod(child->state_prop,0444)<0||
		   ipcbus_chmod(child->events,0444)<0)return errno;
		for(size_t method=0;method<ARRAY_SIZE(methods);method++){
			*handles[method]=ipcbus_create_method(n->bus,info->path,
				methods[method].name,methods[method].callback,child);
			/* The unprivileged child must be able to call them. */
			if(*handles[method]<0||
			   ipcbus_chown(*handles[method],info->uid,-1)<0||
			   ipcbus_chmod(*handles[method],0500)<0)
				return errno;
		}
		if(publish_child(n,index))return errno;
	}
	return 0;
}

static int child_start(netd*n,unsigned index){
	netd_child*child=child_of(n,index);
	const netd_child_desc*info=&child_desc[index];
	char generation[32];
	pid_t pid;
	if(child->pid>0)return 0;
	pid_t parent=getpid();
	child->generation++;
	snprintf(generation,sizeof(generation),"%llu",
		(unsigned long long)child->generation);
	strlcpy(child->epoch,n->epoch,sizeof(child->epoch));
	strlcpy(child->state,"spawning",sizeof(child->state));
	child->bus=0;
	child->configured=false;
	child->spawn_deadline=net_now_ms()+5000;
	pid=fork();
	if(pid<0){
		strlcpy(child->state,"failed",sizeof(child->state));
		snprintf(child->last_error,sizeof(child->last_error),"%s",
			strerror(errno));
		publish_child(n,index);
		return errno;
	}
	if(!pid){
		char*argv[]={"/bin/nettools",(char*)info->name,"--parent-epoch",n->epoch,
			"--generation",generation,NULL};
		(void)prctl(PR_SET_PDEATHSIG,SIGTERM);
		if(getppid()!=parent)_exit(3);
		for(int fd=3;fd<1024;fd++)close(fd);
		execv(argv[0],argv);
		_exit(127);
	}
	child->pid=pid;
	child->stop_requested=false;
	child->restart_requested=false;
	publish_child(n,index);
	return 0;
}

static int child_stop(netd*n,unsigned index,bool release){
	netd_child*child=child_of(n,index);
	const netd_child_desc*info=&child_desc[index];
	ipcbus_value*args;
	if(!child->pid)return 0;
	child->stop_requested=true;
	args=ipcbus_value_map();
	if(args){
		ipcbus_value_set(args,"epoch",ipcbus_value_string(n->epoch));
		ipcbus_value_set(args,"child_generation",ipcbus_value_int(
			(int64_t)child->generation));
		if(index==NETD_CHILD_DHCPD)
			ipcbus_value_set(args,"release",ipcbus_value_bool(release));
		(void)net_bus_call(n->bus,info->control,"Shutdown",args,NULL);
		ipcbus_value_free(args);
	}
	strlcpy(child->state,"stopping",sizeof(child->state));
	child->exit_deadline=net_now_ms()+2000;
	publish_child(n,index);
	return 0;
}

static int child_restart(netd*n,unsigned index){
	netd_child*child=child_of(n,index);
	child->restart_requested=true;
	child->restart_count=0;
	child->window_crashes=0;
	child->window_start=0;
	child->restart_deadline=0;
	child->last_error[0]=0;
	if(child->pid)return child_stop(n,index,index==NETD_CHILD_DHCPD);
	strlcpy(child->state,"stopped",sizeof(child->state));
	return child_start(n,index);
}

int netd_dhcp_start(netd*n){return child_start(n,NETD_CHILD_DHCPD);}
int netd_dhcp_stop(netd*n,bool release){
	return child_stop(n,NETD_CHILD_DHCPD,release);
}
int netd_dhcp_restart(netd*n){return child_restart(n,NETD_CHILD_DHCPD);}
int netd_dns_start(netd*n){return child_start(n,NETD_CHILD_DNSD);}
int netd_dns_stop(netd*n){return child_stop(n,NETD_CHILD_DNSD,false);}
int netd_dns_restart(netd*n){return child_restart(n,NETD_CHILD_DNSD);}

static int child_configure_args(netd*n,ipcbus_writer*w,const char*entry){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"epoch");ipcbus_write_string(w,n->epoch);
	ipcbus_write_key(w,"child_generation");ipcbus_write_int(w,
		n->children[NETD_CHILD_DHCPD].generation);
	ipcbus_write_key(w,"config_generation");ipcbus_write_int(w,n->generation);
	if(entry){
		ipcbus_write_key(w,entry);
	}
	return 0;
}

int netd_dhcp_configure(netd*n){
	ipcbus_writer w;
	int r;
	if(!n->children[NETD_CHILD_DHCPD].pid||!n->children[NETD_CHILD_DHCPD].bus)return 0;
	ipcbus_writer_init(&w,NULL,0);
	child_configure_args(n,&w,NULL);
	ipcbus_write_key(&w,"clients");ipcbus_write_array_begin(&w);
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		netd_profile*p=netd_profile_find(n,c->profile);
		netd_link*link=netd_link_find(n,c->link);
		cJSON*network=p?cJSON_GetObjectItemCaseSensitive(p->value,"network"):NULL;
		if(!link||!network||!net_json_bool(network,"dhcp",false))continue;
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
		strlcpy(n->children[NETD_CHILD_DHCPD].state,"configuring",sizeof(n->children[NETD_CHILD_DHCPD].state));
		n->children[NETD_CHILD_DHCPD].configured=true;
		n->children[NETD_CHILD_DHCPD].config_generation=n->generation;
		publish_child(n,NETD_CHILD_DHCPD);
	}
	return r;
}

int netd_dhcp_start_client(netd*n,netd_connection*connection){
	ipcbus_writer w;
	netd_link*link=netd_link_find(n,connection->link);
	netd_profile*p=netd_profile_find(n,connection->profile);
	cJSON*network=p?cJSON_GetObjectItemCaseSensitive(p->value,"network"):NULL;
	int r;
	if(!link||!network)return ENODEV;
	ipcbus_writer_init(&w,NULL,0);
	child_configure_args(n,&w,"client");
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
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	r=net_bus_call_writer(n->bus,NETD_BUS_PATH"/Dhcp/Control","StartClient",&w,
		NULL);
	return r;
}

int netd_dhcp_stop_client(netd*n,netd_connection*connection,bool release){
	ipcbus_value*args=ipcbus_value_map();
	int r;
	if(!args)return ENOMEM;
	ipcbus_value_set(args,"epoch",ipcbus_value_string(n->epoch));
	ipcbus_value_set(args,"child_generation",ipcbus_value_int(
		(int64_t)n->children[NETD_CHILD_DHCPD].generation));
	ipcbus_value_set(args,"link",ipcbus_value_string(connection->link));
	ipcbus_value_set(args,"release",ipcbus_value_bool(release));
	r=net_bus_call(n->bus,NETD_BUS_PATH"/Dhcp/Control","StopClient",args,NULL);
	ipcbus_value_free(args);
	return r;
}

int netd_dhcp_renew_client(netd*n,netd_connection*connection){
	ipcbus_value*args=ipcbus_value_map();
	int r;
	if(!args)return ENOMEM;
	ipcbus_value_set(args,"epoch",ipcbus_value_string(n->epoch));
	ipcbus_value_set(args,"child_generation",ipcbus_value_int(
		(int64_t)n->children[NETD_CHILD_DHCPD].generation));
	ipcbus_value_set(args,"link",ipcbus_value_string(connection->link));
	r=net_bus_call(n->bus,NETD_BUS_PATH"/Dhcp/Control","RenewClient",args,NULL);
	ipcbus_value_free(args);
	return r;
}

static void child_exited(netd*n,unsigned index,int status){
	netd_child*child=child_of(n,index);
	uint64_t now=net_now_ms();
	unsigned shift;
	if(index==NETD_CHILD_DHCPD)
		for(size_t i=0;i<n->nconnections;i++)
			if(n->connections[i].renew_pending)
				(void)netd_operation_finish(n,&n->connections[i],"failed",
					"DHCP child exited");
	child->last_exit=WIFEXITED(status)?WEXITSTATUS(status):-1;
	child->last_signal=WIFSIGNALED(status)?WTERMSIG(status):0;
	child->pid=0;child->bus=0;child->configured=false;
	child->kill_deadline=0;child->heartbeat_ms=0;
	child->ready_since=0;child->spawn_deadline=0;
	if(child->stop_requested){
		child->stop_requested=false;
		if(child->restart_requested){
			child->restart_requested=false;
			child->restart_deadline=now;
			strlcpy(child->state,"backoff",sizeof(child->state));
		}else{
			strlcpy(child->state,"stopped",sizeof(child->state));
			child->restart_deadline=0;
		}
		publish_child(n,index);
		return;
	}
	if(!child->window_start||now-child->window_start>=60000){
		child->window_start=now;
		child->window_crashes=0;
	}
	child->restart_count++;
	child->window_crashes++;
	shift=MIN(child->restart_count-1,6U);
	strlcpy(child->state,"backoff",sizeof(child->state));
	{
		uint64_t base=MIN((1ULL<<shift)*1000ULL,60000ULL),jitter=0;
		uint32_t random;
		if(getrandom(&random,sizeof(random),GRND_NONBLOCK)==
		   (ssize_t)sizeof(random))jitter=base/4?random%(base/4+1):0;
		child->restart_deadline=now+base+jitter;
	}
	if(child->window_crashes>=5){
		strlcpy(child->state,"failed",sizeof(child->state));
		strlcpy(child->last_error,"child crash limit",
			sizeof(child->last_error));
	}
	publish_child(n,index);
	netd_publish_state(n);
}

void netd_child_exited(netd*n,int status){
	child_exited(n,NETD_CHILD_DHCPD,status);
}

int netd_supervisor_signal(netd*n){
	pid_t pid;
	int status;
	while((pid=waitpid(-1,&status,WNOHANG))>0)
		for(unsigned index=0;index<NETD_CHILD_COUNT;index++)
			if(pid==n->children[index].pid){
				child_exited(n,index,status);
				break;
			}
	return 0;
}

int netd_supervisor_poll(netd*n,int timeout_ms){
	uint64_t now=net_now_ms();
	(void)timeout_ms;
	netd_supervisor_signal(n);
	for(unsigned index=0;index<NETD_CHILD_COUNT;index++){
		netd_child*child=child_of(n,index);
		if(!child->pid&&!strcmp(child->state,"backoff")&&
		   now>=child->restart_deadline)child_start(n,index);
		if(child->pid&&!strcmp(child->state,"stopping")&&
		   now>=child->exit_deadline&&!child->kill_deadline){
			kill(child->pid,SIGTERM);
			child->kill_deadline=now+2000;
		}
		if(child->pid&&child->kill_deadline&&
		   now>=child->kill_deadline){
			kill(child->pid,SIGKILL);
			child->kill_deadline=0;
		}
		if(child->pid&&!strcmp(child->state,"registered")&&
		   !child->configured){
			int r=index==NETD_CHILD_DHCPD?netd_dhcp_configure(n):
				netd_dns_configure(n);
			if(r)snprintf(child->last_error,sizeof(child->last_error),
				"configure: %s",strerror(r));
		}
		if(child->pid&&child->bus&&child->heartbeat_ms&&
		   now-child->heartbeat_ms>15000){
			kill(child->pid,SIGTERM);
			child->heartbeat_ms=now;
			child->kill_deadline=now+2000;
		}
		if(child->pid&&strcmp(child->state,"ready")&&
		   child->spawn_deadline&&now>child->spawn_deadline){
			strlcpy(child->last_error,"child start timeout",
				sizeof(child->last_error));
			kill(child->pid,SIGTERM);
			child->spawn_deadline=0;
			child->kill_deadline=now+2000;
		}
		if(!strcmp(child->state,"ready")&&child->ready_since&&
		   now-child->ready_since>=60000){
			child->ready_since=0;
			child->restart_count=0;
			child->window_crashes=0;
			child->window_start=now;
			publish_child(n,index);
		}
	}
	return 0;
}

static uint64_t lease_expiry(const cJSON*lease){
	if(net_json_bool(lease,"infinite",false))return UINT64_MAX;
	return (uint64_t)MAX(net_json_i64(lease,"expire_ms",0,0,INT64_MAX),0);
}

static int apply_result(netd*n,netd_connection*c,int64_t lease_id,
	bool accepted,const char*message){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"epoch");
	ipcbus_write_string(&w,n->epoch);
	ipcbus_write_key(&w,"child_generation");
	ipcbus_write_int(&w,n->children[NETD_CHILD_DHCPD].generation);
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
	char old_state[24],old_stage[24],old_reason[64];
	uint64_t old_expire=c->lease_expire_ms,old_acquired=c->lease_acquired_ms;
	uint32_t old_id=c->lease_applied_id;
	bool old_applied_flag=c->kernel_applied;
	int64_t id;
	int r;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Dhcp/Clients/%s",c->link);
	if(ipcbus_read_property(n->bus,path,"State",&result)<0)return errno;
	if(result.status<0){r=-result.status;goto done;}
	if(net_bus_to_json(result.value,&state)){r=ENOMEM;goto done;}
	lease=cJSON_GetObjectItemCaseSensitive(state,"lease");
	if(!netd_connection_dhcp(n,c)||!netd_lease_valid(lease)||
	   net_json_i64(lease,"id",0,1,INT64_MAX)!=event_id){
		r=EINVAL;goto done;
	}
	id=net_json_i64(lease,"id",0,1,INT64_MAX);
	old=cJSON_Duplicate(c->lease,1);
	strlcpy(old_state,c->state,sizeof(old_state));
	strlcpy(old_stage,c->stage,sizeof(old_stage));
	strlcpy(old_reason,c->reason,sizeof(old_reason));
	cJSON_Delete(c->lease);
	c->lease=cJSON_Duplicate(lease,1);
	if(!c->lease){c->lease=old;old=NULL;r=ENOMEM;goto done;}
	c->lease_expire_ms=lease_expiry(c->lease);
	r=netd_apply_connection(n,c);
	if(r){
		cJSON_Delete(c->lease);
		c->lease=old;old=NULL;
		c->lease_expire_ms=old_expire;
		c->lease_acquired_ms=old_acquired;
		c->lease_applied_id=old_id;
		c->kernel_applied=old_applied_flag;
		strlcpy(c->state,old_state,sizeof(c->state));
		strlcpy(c->stage,old_stage,sizeof(c->stage));
		strlcpy(c->reason,old_reason,sizeof(c->reason));
		if(c->renew_pending)(void)netd_operation_finish(n,c,"failed",strerror(r));
	}
	if(acknowledge)apply_result(n,c,id,!r,r?strerror(r):NULL);
done:
	cJSON_Delete(old);
	cJSON_Delete(state);
	ipcbus_result_release(n->bus,&result);
	return r;
}

int netd_dhcp_handle_event(netd*n,int bus,ipcbus_view event){
	const char*kind=ipcbus_view_string(ipcbus_view_get(event,"kind"),NULL);
	const char*link=ipcbus_view_string(ipcbus_view_get(event,"link"),NULL);
	const char*epoch=ipcbus_view_string(ipcbus_view_get(event,"epoch"),NULL);
	netd_connection*c=link?netd_connection_by_link(n,link):NULL;
	int64_t generation,lease_id;
	if(!kind||!c||!epoch||!bus||bus!=n->children[NETD_CHILD_DHCPD].bus||
	   strcmp(epoch,n->children[NETD_CHILD_DHCPD].epoch)||
	   !ipcbus_view_int(ipcbus_view_get(event,"generation"),&generation)||
	   generation<0||(uint64_t)generation!=n->children[NETD_CHILD_DHCPD].generation)return 0;
	if(!ipcbus_view_int(ipcbus_view_get(event,"lease_id"),&lease_id)||
	   lease_id<=0)lease_id=0;
	if(!strcmp(kind,"lease-offered")||!strcmp(kind,"bound")||
	   !strcmp(kind,"renewed")||!strcmp(kind,"rebound")){
		if(lease_id)apply_dhcp_state(n,c,lease_id,
			!strcmp(kind,"lease-offered"));
	}else if(!strcmp(kind,"expired")||!strcmp(kind,"nak")||
		!strcmp(kind,"error")){
		if(c->renew_pending)(void)netd_operation_finish(n,c,"failed",kind);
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
