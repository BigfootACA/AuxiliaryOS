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

#define CHILD_PATH NETD_BUS_PATH "/Children/dhcpd"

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

static int publish_child(netd*n){
	cJSON*state=cJSON_CreateObject();
	if(!state)return ENOMEM;
	cJSON_AddStringToObject(state,"kind","dhcpd");
	if(n->dhcpd.pid>0)cJSON_AddNumberToObject(state,"pid",n->dhcpd.pid);
	cJSON_AddNumberToObject(state,"child_generation",(double)n->dhcpd.generation);
	cJSON_AddStringToObject(state,"state",n->dhcpd.state);
	cJSON_AddNumberToObject(state,"restart_count",n->dhcpd.restart_count);
	if(n->dhcpd.last_exit>=0)cJSON_AddNumberToObject(state,"last_exit",n->dhcpd.last_exit);
	if(n->dhcpd.last_signal)cJSON_AddNumberToObject(state,"last_signal",n->dhcpd.last_signal);
	cJSON*error=cJSON_CreateObject();
	if(error){
		cJSON_AddNumberToObject(error,"code",n->dhcpd.last_error[0]?EIO:0);
		cJSON_AddStringToObject(error,"name",n->dhcpd.last_error[0]?"Failed":"None");
		cJSON_AddStringToObject(error,"message",n->dhcpd.last_error);
		cJSON_AddItemToObject(state,"last_error",error);
	}
	if(n->dhcpd.state_prop>=0){
		ipcbus_writer w;int r;
		ipcbus_writer_init(&w,NULL,0);net_json_write(&w,state);
		r=ipcbus_property_set_writer(n->dhcpd.state_prop,&w);
		ipcbus_writer_fini(&w);
		(void)r;
	}
	cJSON_Delete(state);
	return 0;
}

static int child_hello(netd*n,ipcbus_call*call,const ipcbus_message*msg){
	ipcbus_view value=msg->value;
	const char*epoch=ipcbus_view_string(ipcbus_view_get(value,"epoch"),NULL);
	int64_t generation,version=0;
	cJSON*reply;
	if(!n->dhcpd.pid||!epoch||strcmp(epoch,n->dhcpd.epoch)||
	   !ipcbus_view_int(ipcbus_view_get(value,"child_generation"),&generation)||
	   (uint64_t)generation!=n->dhcpd.generation||
	   !ipcbus_view_int(ipcbus_view_get(value,"version"),&version)||version!=1)
		return netd_call_error(call,ESTALE,"child hello mismatch");
	if(msg->uid!=NETD_DHCP_UID||msg->tgid!=n->dhcpd.pid)
		return netd_call_error(call,EACCES,"child identity mismatch");
	if(n->dhcpd.bus&&n->dhcpd.bus!=msg->bus)
		return netd_call_error(call,EACCES,"child bus mismatch");
	n->dhcpd.bus=msg->bus;
	strlcpy(n->dhcpd.state,"registered",sizeof(n->dhcpd.state));
	publish_child(n);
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

static bool child_identity(netd*n,const ipcbus_message*msg){
	const char*epoch=ipcbus_view_string(ipcbus_view_get(msg->value,"epoch"),
		NULL);
	int64_t generation;
	return msg->uid==NETD_DHCP_UID&&msg->tgid==n->dhcpd.pid&&
		msg->bus==n->dhcpd.bus&&
		epoch&&!strcmp(epoch,n->dhcpd.epoch)&&
		ipcbus_view_int(ipcbus_view_get(msg->value,"child_generation"),
			&generation)&&(uint64_t)generation==n->dhcpd.generation;
}

static bool child_config_generation(netd*n,const ipcbus_message*msg){
	int64_t generation;
	return ipcbus_view_int(ipcbus_view_get(msg->value,"config_generation"),
		&generation)&&generation>=0&&
		(uint64_t)generation==n->dhcpd.config_generation;
}

static int child_method(netd*n,const char*name,ipcbus_call*call,
	const ipcbus_message*msg){
	if(!strcmp(name,"Hello"))return child_hello(n,call,msg);
	if(!child_identity(n,msg))return netd_call_error(call,EACCES,
		"child identity mismatch");
	if(!strcmp(name,"Ready")){
		if(!child_config_generation(n,msg))
			return netd_call_error(call,ESTALE,"child configuration mismatch");
		strlcpy(n->dhcpd.state,"ready",sizeof(n->dhcpd.state));
		n->dhcpd.heartbeat_ms=net_now_ms();
		n->dhcpd.ready_since=net_now_ms();
		n->dhcpd.spawn_deadline=0;
		publish_child(n);
		netd_publish_state(n);
		return child_reply(call,NULL);
	}
	if(!strcmp(name,"Heartbeat")){
		if(!child_config_generation(n,msg))
			return netd_call_error(call,ESTALE,"child configuration mismatch");
		n->dhcpd.heartbeat_ms=net_now_ms();
		return child_reply(call,NULL);
	}
	if(!strcmp(name,"Report")){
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
	int r;
	if(ipcbus_set_policy(n->bus,CHILD_PATH,0,-1)<0)return errno;
	n->dhcpd.state_prop=ipcbus_create_property(n->bus,CHILD_PATH,"State",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	n->dhcpd.events=ipcbus_create_channel(n->bus,CHILD_PATH,"Events");
	if(n->dhcpd.state_prop<0||n->dhcpd.events<0)goto fail;
	if(ipcbus_chmod(n->dhcpd.state_prop,0444)<0||
	   ipcbus_chmod(n->dhcpd.events,0444)<0)goto fail;
	{
		const struct{
			const char*name;
			ipcbus_method_cb callback;
			int*handle;
		}methods[]={
			{"Hello",child_method_Hello,&n->dhcpd.hello},
			{"Ready",child_method_Ready,&n->dhcpd.ready},
			{"Heartbeat",child_method_Heartbeat,&n->dhcpd.heartbeat},
			{"Report",child_method_Report,&n->dhcpd.report},
		};
		for(size_t i=0;i<ARRAY_SIZE(methods);i++){
			*methods[i].handle=ipcbus_create_method(n->bus,CHILD_PATH,
				methods[i].name,methods[i].callback,n);
			// the unprivileged child must be able to call them
			if(*methods[i].handle<0||
			   ipcbus_chown(*methods[i].handle,NETD_DHCP_UID,-1)<0||
			   ipcbus_chmod(*methods[i].handle,0500)<0)
				goto fail;
		}
	}
	n->dhcpd.pid=0;n->dhcpd.bus=0;n->dhcpd.generation=0;
	n->dhcpd.last_exit=n->dhcpd.last_signal=-1;
	strlcpy(n->dhcpd.state,"stopped",sizeof(n->dhcpd.state));
	r=publish_child(n);
	return r;
fail:
	r=errno;return r;
}

int netd_dhcp_start(netd*n){
	char generation[32];
	pid_t pid;
	if(n->dhcpd.pid>0)return 0;
	pid_t parent=getpid();
	n->dhcpd.generation++;
	snprintf(generation,sizeof(generation),"%llu",
		(unsigned long long)n->dhcpd.generation);
	strlcpy(n->dhcpd.epoch,n->epoch,sizeof(n->dhcpd.epoch));
	strlcpy(n->dhcpd.state,"spawning",sizeof(n->dhcpd.state));
	n->dhcpd.bus=0;n->dhcpd.configured=false;
	n->dhcpd.spawn_deadline=net_now_ms()+5000;
	pid=fork();
	if(pid<0){
		strlcpy(n->dhcpd.state,"failed",sizeof(n->dhcpd.state));
		snprintf(n->dhcpd.last_error,sizeof(n->dhcpd.last_error),"%s",strerror(errno));
		publish_child(n);
		return errno;
	}
	if(!pid){
		char*argv[]={"/bin/nettools","dhcpd","--parent-epoch",n->epoch,
			"--generation",generation,NULL};
		(void)prctl(PR_SET_PDEATHSIG,SIGTERM);
		if(getppid()!=parent)_exit(3);
		for(int fd=3;fd<1024;fd++)close(fd);
		execv(argv[0],argv);
		_exit(127);
	}
	n->dhcpd.pid=pid;
	n->dhcpd.stop_requested=false;
	n->dhcpd.restart_requested=false;
	publish_child(n);
	return 0;
}

int netd_dhcp_stop(netd*n,bool release){
	ipcbus_value*args;
	if(!n->dhcpd.pid)return 0;
	n->dhcpd.stop_requested=true;
	args=ipcbus_value_map();
	if(args){
		ipcbus_value_set(args,"epoch",ipcbus_value_string(n->epoch));
		ipcbus_value_set(args,"child_generation",ipcbus_value_int(
			(int64_t)n->dhcpd.generation));
		ipcbus_value_set(args,"release",ipcbus_value_bool(release));
		(void)net_bus_call(n->bus,NETD_BUS_PATH"/Dhcp/Control","Shutdown",args,
			NULL);
		ipcbus_value_free(args);
	}
	strlcpy(n->dhcpd.state,"stopping",sizeof(n->dhcpd.state));
	n->dhcpd.exit_deadline=net_now_ms()+2000;
	publish_child(n);
	return 0;
}

int netd_dhcp_restart(netd*n){
	n->dhcpd.restart_requested=true;
	n->dhcpd.restart_count=0;
	n->dhcpd.window_crashes=0;
	n->dhcpd.window_start=0;
	n->dhcpd.restart_deadline=0;
	n->dhcpd.last_error[0]=0;
	if(n->dhcpd.pid)return netd_dhcp_stop(n,true);
	strlcpy(n->dhcpd.state,"stopped",sizeof(n->dhcpd.state));
	return netd_dhcp_start(n);
}

static int child_configure_args(netd*n,ipcbus_writer*w,const char*entry){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"epoch");ipcbus_write_string(w,n->epoch);
	ipcbus_write_key(w,"child_generation");ipcbus_write_int(w,
		n->dhcpd.generation);
	ipcbus_write_key(w,"config_generation");ipcbus_write_int(w,n->generation);
	if(entry){
		ipcbus_write_key(w,entry);
	}
	return 0;
}

int netd_dhcp_configure(netd*n){
	ipcbus_writer w;
	int r;
	if(!n->dhcpd.pid||!n->dhcpd.bus)return 0;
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
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=net_bus_call_writer(n->bus,NETD_BUS_PATH"/Dhcp/Control","Configure",&w,
		NULL);
	if(!r){
		strlcpy(n->dhcpd.state,"configuring",sizeof(n->dhcpd.state));
		n->dhcpd.configured=true;
		n->dhcpd.config_generation=n->generation;
		publish_child(n);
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
		(int64_t)n->dhcpd.generation));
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
		(int64_t)n->dhcpd.generation));
	ipcbus_value_set(args,"link",ipcbus_value_string(connection->link));
	r=net_bus_call(n->bus,NETD_BUS_PATH"/Dhcp/Control","RenewClient",args,NULL);
	ipcbus_value_free(args);
	return r;
}

void netd_child_exited(netd*n,int status){
	uint64_t now=net_now_ms();
	unsigned shift;
	for(size_t i=0;i<n->nconnections;i++)if(n->connections[i].renew_pending)
		(void)netd_operation_finish(n,&n->connections[i],"failed",
			"DHCP child exited");
	n->dhcpd.last_exit=WIFEXITED(status)?WEXITSTATUS(status):-1;
	n->dhcpd.last_signal=WIFSIGNALED(status)?WTERMSIG(status):0;
	n->dhcpd.pid=0;n->dhcpd.bus=0;n->dhcpd.configured=false;
	n->dhcpd.kill_deadline=0;n->dhcpd.heartbeat_ms=0;
	n->dhcpd.ready_since=0;n->dhcpd.spawn_deadline=0;
	if(n->dhcpd.stop_requested){
		n->dhcpd.stop_requested=false;
		if(n->dhcpd.restart_requested){
			n->dhcpd.restart_requested=false;
			n->dhcpd.restart_deadline=now;
			strlcpy(n->dhcpd.state,"backoff",sizeof(n->dhcpd.state));
		}else{
			strlcpy(n->dhcpd.state,"stopped",sizeof(n->dhcpd.state));
			n->dhcpd.restart_deadline=0;
		}
		publish_child(n);
		return;
	}
	if(!n->dhcpd.window_start||now-n->dhcpd.window_start>=60000){
		n->dhcpd.window_start=now;
		n->dhcpd.window_crashes=0;
	}
	n->dhcpd.restart_count++;
	n->dhcpd.window_crashes++;
	shift=MIN(n->dhcpd.restart_count-1,6U);
	strlcpy(n->dhcpd.state,"backoff",sizeof(n->dhcpd.state));
	{
		uint64_t base=MIN((1ULL<<shift)*1000ULL,60000ULL),jitter=0;
		uint32_t random;
		if(getrandom(&random,sizeof(random),GRND_NONBLOCK)==
		   (ssize_t)sizeof(random))jitter=base/4?random%(base/4+1):0;
		n->dhcpd.restart_deadline=now+base+jitter;
	}
	if(n->dhcpd.window_crashes>=5){
		strlcpy(n->dhcpd.state,"failed",sizeof(n->dhcpd.state));
		strlcpy(n->dhcpd.last_error,"child crash limit",sizeof(n->dhcpd.last_error));
	}
	publish_child(n);
	netd_publish_state(n);
}

int netd_supervisor_signal(netd*n){
	pid_t pid;
	int status;
	while((pid=waitpid(-1,&status,WNOHANG))>0)
		if(pid==n->dhcpd.pid)netd_child_exited(n,status);
	return 0;
}

int netd_supervisor_poll(netd*n,int timeout_ms){
	uint64_t now=net_now_ms();
	(void)timeout_ms;
	netd_supervisor_signal(n);
	if(!n->dhcpd.pid&&!strcmp(n->dhcpd.state,"backoff")&&
	   now>=n->dhcpd.restart_deadline)netd_dhcp_start(n);
	if(n->dhcpd.pid&&!strcmp(n->dhcpd.state,"stopping")&&
	   now>=n->dhcpd.exit_deadline&&!n->dhcpd.kill_deadline){
		kill(n->dhcpd.pid,SIGTERM);
		n->dhcpd.kill_deadline=now+2000;
	}
	if(n->dhcpd.pid&&n->dhcpd.kill_deadline&&now>=n->dhcpd.kill_deadline){
		kill(n->dhcpd.pid,SIGKILL);
		n->dhcpd.kill_deadline=0;
	}
	if(n->dhcpd.pid&&!strcmp(n->dhcpd.state,"registered")&&!n->dhcpd.configured)
		netd_dhcp_configure(n);
	if(n->dhcpd.pid&&n->dhcpd.bus&&n->dhcpd.heartbeat_ms&&
	   now-n->dhcpd.heartbeat_ms>15000){
		kill(n->dhcpd.pid,SIGTERM);
		n->dhcpd.heartbeat_ms=now;
		n->dhcpd.kill_deadline=now+2000;
	}
	if(n->dhcpd.pid&&strcmp(n->dhcpd.state,"ready")&&
	   n->dhcpd.spawn_deadline&&now>n->dhcpd.spawn_deadline){
		strlcpy(n->dhcpd.last_error,"child start timeout",
			sizeof(n->dhcpd.last_error));
		kill(n->dhcpd.pid,SIGTERM);
		n->dhcpd.spawn_deadline=0;
		n->dhcpd.kill_deadline=now+2000;
	}
	if(!strcmp(n->dhcpd.state,"ready")&&n->dhcpd.ready_since&&
	   now-n->dhcpd.ready_since>=60000){
		n->dhcpd.ready_since=0;
		n->dhcpd.restart_count=0;
		n->dhcpd.window_crashes=0;
		n->dhcpd.window_start=now;
		publish_child(n);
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
	ipcbus_write_int(&w,n->dhcpd.generation);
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
	if(!kind||!c||!epoch||!bus||bus!=n->dhcpd.bus||
	   strcmp(epoch,n->dhcpd.epoch)||
	   !ipcbus_view_int(ipcbus_view_get(event,"generation"),&generation)||
	   generation<0||(uint64_t)generation!=n->dhcpd.generation)return 0;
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
