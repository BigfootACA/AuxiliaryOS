/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"dhcpd.h"

static const char*view_string(ipcbus_view value,const char*key){
	return ipcbus_view_string(ipcbus_view_get(value,key),NULL);
}

static dhcpd*running;

static void parent_done(int bus,int async,const ipcbus_message*msg,void*data){
	dhcpd*d=data;
	(void)bus;(void)async;
	if(msg->type==IPCBUS_MSG_REPLY&&msg->error)d->stop=1;
}

static __attribute__((noinline)) void parent_call(dhcpd*d,const char*name,
	ipcbus_value*args){
	if(ipcbus_call_method_async(d->bus,DHCPD_PARENT_CHILD,name,args,0,
		parent_done,d)<0)d->stop=1;
	ipcbus_value_free(args);
}

static __attribute__((noinline)) int reply(ipcbus_call*call,
	const cJSON*value){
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

static int error(ipcbus_call*call,int code,const char*message){
	return ipcbus_reply_error(call,-code,"org.auxiliary.Network.Error.Failed",
		message);
}

static dhcp_client*find(dhcpd*d,const char*link){
	for(size_t i=0;i<d->nclients;i++)if(!strcmp(d->clients[i].link,link))
		return &d->clients[i];
	return NULL;
}

static void publish_events(dhcpd*d,const char*kind,dhcp_client*c){
	cJSON*event=cJSON_CreateObject();
	if(!event)return;
	cJSON_AddStringToObject(event,"epoch",d->epoch);
	cJSON_AddNumberToObject(event,"generation",(double)d->child_generation);
	cJSON_AddStringToObject(event,"kind",kind);
	if(c)cJSON_AddStringToObject(event,"link",c->link);
	if(c&&c->lease.id)cJSON_AddNumberToObject(event,"lease_id",c->lease.id);
	if(d->events>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);net_json_write(&w,event);
		ipcbus_send_channel_writer(d->events,&w);ipcbus_writer_fini(&w);
	}
	if(d->control_events>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);net_json_write(&w,event);
		ipcbus_send_channel_writer(d->control_events,&w);ipcbus_writer_fini(&w);
	}
	cJSON_Delete(event);
	if(c&&(!strcmp(kind,"bound")||!strcmp(kind,"renewed")||
	   !strcmp(kind,"rebound"))){
		ipcbus_value*args=ipcbus_value_map();
		ipcbus_value*value=NULL;
		cJSON*lease=cJSON_CreateObject();
		if(args&&lease){
			dhcp_options_write_json(&c->lease,lease);
			if(!net_json_to_bus(lease,&value)){
				ipcbus_value_set(args,"epoch",ipcbus_value_string(d->epoch));
				ipcbus_value_set(args,"child_generation",ipcbus_value_int(
					(int64_t)d->child_generation));
				ipcbus_value_set(args,"kind",ipcbus_value_string(kind));
				ipcbus_value_set(args,"link",ipcbus_value_string(c->link));
				if(ipcbus_value_set(args,"lease",value)<0)value=NULL;
				else parent_call(d,"Report",args);
				args=NULL;
			}
		}
		ipcbus_value_free(value);
		ipcbus_value_free(args);
		cJSON_Delete(lease);
	}
}

__attribute__((noinline)) void dhcp_client_publish(dhcpd*d,dhcp_client*c,
	const char*kind){
	cJSON*state=cJSON_CreateObject();
	if(!state)return;
	cJSON_AddStringToObject(state,"link",c->link);
	cJSON_AddStringToObject(state,"state",c->state);
	if(c->lease.id){
		cJSON*lease=cJSON_CreateObject();
		if(lease){
			dhcp_options_write_json(&c->lease,lease);
			cJSON_AddItemToObject(state,"lease",lease);
		}
	}
	cJSON_AddNumberToObject(state,"attempt",c->attempts);
	if(c->deadline)cJSON_AddNumberToObject(state,"next_action_ms",
		(double)c->deadline);
	{
		cJSON*problem=cJSON_CreateObject();
		cJSON_AddNumberToObject(problem,"code",c->last_error[0]?EIO:0);
		cJSON_AddStringToObject(problem,"name",c->last_error[0]?"Failed":"None");
		cJSON_AddStringToObject(problem,"message",c->last_error);
		cJSON_AddItemToObject(state,"last_error",problem);
	}
	if(c->state_prop>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);net_json_write(&w,state);
		ipcbus_property_set_writer(c->state_prop,&w);ipcbus_writer_fini(&w);
	}
	if(c->events>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);net_json_write(&w,state);
		ipcbus_send_channel_writer(c->events,&w);ipcbus_writer_fini(&w);
	}
	cJSON_Delete(state);
	publish_events(d,kind,c);
}

static int create_client(dhcpd*d,dhcp_client*c){
	char path[NETD_PATH_MAX];
	if(c->state_prop>=0)return 0;
	if(snprintf(path,sizeof(path),DHCPD_BUS_PATH"/Clients/%s",c->link)>=
	   (int)sizeof(path))return ENAMETOOLONG;
	c->state_prop=ipcbus_create_property(d->bus,path,"State",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(c->state_prop<0)return errno;
	if(ipcbus_chmod(c->state_prop,0444)<0)return errno;
	c->events=ipcbus_create_channel(d->bus,path,"Events");
	if(c->events<0)return errno;
	if(ipcbus_chmod(c->events,0444)<0)return errno;
	return 0;
}

static int configured(dhcpd*d,dhcp_client*c,ipcbus_view value){
	ipcbus_view kernel=ipcbus_view_get(value,"kernel");
	const char*link=view_string(value,"link");
	const void*hardware=ipcbus_view_blob(ipcbus_view_get(value,"hardware"),
		&c->hardware_len);
	int64_t ifindex,incarnation,mtu,timeout,generation;
	(void)d;
	if(!link||!hardware||c->hardware_len!=6||
	   !ipcbus_view_int(ipcbus_view_get(kernel,"ifindex"),&ifindex)||
	   !ipcbus_view_int(ipcbus_view_get(kernel,"incarnation"),&incarnation)||
	   !ipcbus_view_int(ipcbus_view_get(value,"mtu"),&mtu)||
	   !ipcbus_view_int(ipcbus_view_get(value,"timeout_ms"),&timeout)||
	   !ipcbus_view_int(ipcbus_view_get(value,"config_generation"),&generation)||
	   ifindex<=0||ifindex>UINT_MAX||incarnation<=0||incarnation>UINT_MAX||
	   mtu<68||mtu>65535||timeout<1000||timeout>300000||generation<0)
		return EINVAL;
	strlcpy(c->link,link,sizeof(c->link));
	c->ifindex=(unsigned)ifindex;c->incarnation=(unsigned)incarnation;
	memcpy(c->hardware,hardware,6);c->mtu=(unsigned)mtu;
	c->timeout_ms=(unsigned)timeout;c->config_generation=(uint64_t)generation;
	return 0;
}

static __attribute__((noinline)) int start_client(dhcpd*d,ipcbus_view value){
	const char*link=view_string(value,"link");
	dhcp_client*c;
	int r;
	if(!link)return EINVAL;
	if(!(c=find(d,link))){
		if(d->nclients>=ARRAY_SIZE(d->clients))return ENOSPC;
		c=&d->clients[d->nclients++];memset(c,0,sizeof(*c));
		c->socket=c->arp_socket=c->state_prop=c->events=-1;
	}
	if((r=configured(d,c,value)))return r;
	if((r=create_client(d,c)))return r;
	if((r=dhcp_client_start(d,c)))return r;
	dhcp_client_publish(d,c,"state-changed");
	return 0;
}

static bool identity(dhcpd*d,const ipcbus_message*msg){
	const char*epoch=view_string(msg->value,"epoch");
	int64_t generation;
	return msg->uid==0&&
		msg->tgid==d->controller_tgid&&msg->bus==d->controller_bus&&epoch&&
		!strcmp(epoch,d->epoch)&&
		ipcbus_view_int(ipcbus_view_get(msg->value,"child_generation"),
			&generation)&&(uint64_t)generation==d->child_generation;
}

static __attribute__((noinline)) int configure(dhcpd*d,ipcbus_call*call,
	ipcbus_view value){
	ipcbus_view clients=ipcbus_view_get(value,"clients");
	ipcbus_view servers=ipcbus_view_get(value,"servers");
	bool seen[DHCPD_MAX_CLIENTS]={0};
	bool seen_servers[DHCPD_MAX_SERVERS]={0};
	static bool store_loaded;
	int64_t generation;
	int r;
	if(!ipcbus_view_int(ipcbus_view_get(value,"config_generation"),&generation)||
	   generation<0)return error(call,EINVAL,"invalid configure generation");
	for(size_t i=0;i<ipcbus_view_count(clients);i++){
		const char*link=view_string(ipcbus_view_at(clients,i),"link");
		dhcp_client*c=link?find(d,link):NULL;
		if((r=start_client(d,ipcbus_view_at(clients,i))))
			return error(call,r,"configure client");
		if(!c)c=find(d,link);
		if(c)seen[c-d->clients]=true;
	}
	for(size_t i=0;i<d->nclients;i++)
		if(!seen[i])dhcp_client_stop(d,&d->clients[i],false);
	for(size_t i=0;i<ipcbus_view_count(servers);i++){
		ipcbus_view item=ipcbus_view_at(servers,i);
		const char*id=view_string(item,"id");
		dhcp_server*server=NULL;
		if(!id)return error(call,EINVAL,"server id");
		for(size_t j=0;j<d->nservers;j++)
			if(d->servers[j].configured&&!strcmp(d->servers[j].config.id,id)){
				server=&d->servers[j];
				break;
			}
		if(!server){
			if(d->nservers>=ARRAY_SIZE(d->servers))
				return error(call,ENOSPC,"too many servers");
			server=&d->servers[d->nservers++];
			memset(server,0,sizeof(*server));
			server->socket=server->arp_socket=server->state_prop=-1;
			server->events=server->leases_method=-1;
		}
		if((r=dhcp_server_configure(d,item,server)))
			return error(call,r,"configure server");
		seen_servers[server-d->servers]=true;
	}
	if(!store_loaded){
		store_loaded=true;
		if((r=dhcp_server_store_load(d)))
			fprintf(stderr,"dhcpd: cannot load server leases: %s\n",
				strerror(r));
	}
	for(size_t i=0;i<d->nservers;i++){
		dhcp_server*server=&d->servers[i];
		if(seen_servers[i]){
			if(!server->running&&(r=dhcp_server_start(d,server)))
				return error(call,r,"start server");
			(void)dhcp_server_info(server,d);
		}else if(server->configured){
			dhcp_server_stop(d,server,true);
			server->configured=false;
		}
	}
	d->config_generation=(uint64_t)generation;
	d->ready_pending=true;
	{
		ipcbus_writer w;cJSON*answer=cJSON_CreateObject();
		cJSON_AddNumberToObject(answer,"config_generation",(double)generation);
		ipcbus_writer_init(&w,NULL,0);net_json_write(&w,answer);
		r=ipcbus_reply_writer(call,0,&w);ipcbus_writer_fini(&w);
		cJSON_Delete(answer);
	}
	return r<0?-errno:r;
}

static __attribute__((noinline)) int snapshot(dhcpd*d,ipcbus_call*call){
	cJSON*root=cJSON_CreateObject(),*clients=cJSON_CreateArray();
	cJSON*servers=cJSON_CreateArray();
	char*text;size_t size=0;void*map=NULL;int fd,r;
	if(!root||!clients||!servers)return error(call,ENOMEM,"snapshot");
	for(size_t i=0;i<d->nclients;i++){
		dhcp_client*c=&d->clients[i];cJSON*item=cJSON_CreateObject();
		if(!item)continue;
		cJSON_AddStringToObject(item,"link",c->link);
		cJSON_AddStringToObject(item,"state",c->state);
		cJSON_AddNumberToObject(item,"attempt",c->attempts);
		cJSON_AddItemToArray(clients,item);
	}
	cJSON_AddItemToObject(root,"clients",clients);
	for(size_t i=0;i<d->nservers;i++)if(d->servers[i].configured){
		cJSON*item=cJSON_CreateObject();
		unsigned active=0,offered=0,declined=0;
		if(!item)continue;
		for(size_t j=0;j<d->servers[i].nleases;j++){
			dhcp_lease_state state=d->servers[i].leases[j].state;
			if(state==DHCP_ADDRESS_BOUND)active++;
			else if(state==DHCP_ADDRESS_OFFERED||
				state==DHCP_ADDRESS_PROBING)offered++;
			else if(state==DHCP_ADDRESS_DECLINED)declined++;
		}
		cJSON_AddStringToObject(item,"id",d->servers[i].config.id);
		cJSON_AddStringToObject(item,"link",d->servers[i].config.link);
		cJSON_AddBoolToObject(item,"running",d->servers[i].running);
		cJSON_AddNumberToObject(item,"active",active);
		cJSON_AddNumberToObject(item,"offered",offered);
		cJSON_AddNumberToObject(item,"declined",declined);
		cJSON_AddItemToArray(servers,item);
	}
	cJSON_AddItemToObject(root,"servers",servers);
	text=net_json_print(root,&size);cJSON_Delete(root);
	if(!text)return error(call,ENOMEM,"snapshot");
	if((fd=ipcbus_shm_create("dhcpd-snapshot",size,&map))<0){
		free(text);return error(call,errno,"snapshot shm");
	}
	memcpy(map,text,size);free(text);munmap(map,size);
	{
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"config_generation");
		ipcbus_write_int(&w,d->config_generation);
		ipcbus_write_key(&w,"data");
		ipcbus_write_shm(&w,fd,0,size,false);
		ipcbus_write_key(&w,"size");ipcbus_write_int(&w,size);
		ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
		ipcbus_write_map_end(&w);
		r=ipcbus_reply_writer(call,0,&w);ipcbus_writer_fini(&w);
	}
	close(fd);
	return r<0?-errno:r;
}

static __attribute__((noinline)) int control_method(dhcpd*d,const char*name,
	ipcbus_call*call,const ipcbus_message*msg){
	if(!identity(d,msg))return error(call,EACCES,"child identity mismatch");
	if(!strcmp(name,"Configure"))return configure(d,call,msg->value);
	if(!strcmp(name,"StartClient")){
		int r=start_client(d,ipcbus_view_get(msg->value,"client"));
		return r?error(call,r,"start client"):reply(call,NULL);
	}
	if(!strcmp(name,"StopClient")){
		dhcp_client*c=find(d,view_string(msg->value,"link"));
		bool release;
		if(!c)return error(call,ENOENT,"client not found");
		if(!ipcbus_view_bool(ipcbus_view_get(msg->value,"release"),&release))
			release=true;
		dhcp_client_stop(d,c,release);
		return reply(call,NULL);
	}
	if(!strcmp(name,"RenewClient")){
		dhcp_client*c=find(d,view_string(msg->value,"link"));
		if(!c)return error(call,ENOENT,"client not found");
		c->deadline=0;
		return dhcp_client_renew(c)?error(call,EINVAL,"renew"):reply(call,NULL);
	}
	if(!strcmp(name,"ApplyResult")){
		dhcp_client*c=find(d,view_string(msg->value,"link"));
		int64_t lease_id;
		bool accepted;
		const char*message=NULL;
		ipcbus_view detail=ipcbus_view_get(msg->value,"error");
		if(!c)return error(call,ENOENT,"client not found");
		if(!ipcbus_view_int(ipcbus_view_get(msg->value,"lease_id"),
			&lease_id)||lease_id<=0||lease_id>UINT32_MAX||
		   !ipcbus_view_bool(ipcbus_view_get(msg->value,"accepted"),
			&accepted))return error(call,EINVAL,"invalid apply result");
		if(detail.at)message=view_string(detail,"message");
		dhcp_client_apply(d,c,accepted,message);
		(void)dhcp_client_worker_kick(c);
		return reply(call,NULL);
	}
	if(!strcmp(name,"Snapshot"))return snapshot(d,call);
	if(!strcmp(name,"Shutdown")){
		bool release=true;dhcpd*ctx=d;
		ipcbus_view_bool(ipcbus_view_get(msg->value,"release"),&release);
		for(size_t i=0;i<d->nclients;i++)dhcp_client_stop(d,&d->clients[i],
			release);
		for(size_t i=0;i<d->nservers;i++)
			if(d->servers[i].configured)dhcp_server_stop(d,&d->servers[i],
				true);
		(void)dhcp_server_store_save(d);
		reply(call,NULL);ctx->stop=1;return 0;
	}
	return error(call,EOPNOTSUPP,"unsupported method");
}

#define CONTROL_METHOD(_name) \
static int control_##_name(int bus,ipcbus_call*call,const ipcbus_message*msg, \
	void*data){ \
	(void)bus; \
	return control_method(data,#_name,call,msg); \
}

CONTROL_METHOD(Configure)
CONTROL_METHOD(StartClient)
CONTROL_METHOD(StopClient)
CONTROL_METHOD(RenewClient)
CONTROL_METHOD(ApplyResult)
CONTROL_METHOD(Snapshot)
CONTROL_METHOD(Shutdown)

static void parent_event(int bus,int sub,const ipcbus_message*msg,void*data){
	dhcpd*d=data;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_LOST||msg->type==IPCBUS_MSG_HANGUP)d->stop=1;
}

static void signal_stop(int number){
	(void)number;
	if(running)running->stop=1;
}

static __attribute__((noinline)) uint64_t child_hello(dhcpd*d){
	ipcbus_value*args=ipcbus_value_map();ipcbus_result hello={0};
	int64_t controller_pid,controller_bus,heartbeat;
	if(!args)return 0;
	ipcbus_value_set(args,"epoch",ipcbus_value_string(d->epoch));
	ipcbus_value_set(args,"child_generation",ipcbus_value_int(
		(int64_t)d->child_generation));
	ipcbus_value_set(args,"version",ipcbus_value_int(1));
	if(ipcbus_call_method(d->bus,DHCPD_PARENT_CHILD,"Hello",args,&hello)<0){
		ipcbus_value_free(args);
		return 0;
	}
	ipcbus_value_free(args);
	if(hello.status<0||!ipcbus_view_int(ipcbus_view_get(hello.value,
		"controller_tgid"),&controller_pid)||
	   !ipcbus_view_int(ipcbus_view_get(hello.value,"controller_bus"),
		&controller_bus)||
	   !ipcbus_view_int(ipcbus_view_get(hello.value,"heartbeat_ms"),
		&heartbeat)||controller_pid!=getppid()||controller_bus<=0||
	   heartbeat<=0){
		ipcbus_result_release(d->bus,&hello);
		return 0;
	}
	d->controller_tgid=(pid_t)controller_pid;
	d->controller_bus=(uint64_t)controller_bus;
	ipcbus_result_release(d->bus,&hello);
	return (uint64_t)heartbeat;
}

int dhcpd_main(int argc,char**argv){
	static const struct{
		const char*name;
		ipcbus_method_cb callback;
	}methods[]={
		{"Configure",control_Configure},
		{"StartClient",control_StartClient},
		{"StopClient",control_StopClient},
		{"RenewClient",control_RenewClient},
		{"ApplyResult",control_ApplyResult},
		{"Snapshot",control_Snapshot},
		{"Shutdown",control_Shutdown},
	};
	dhcpd*d=calloc(1,sizeof(*d));
	struct pollfd*fds;
	size_t*server_fd;
	uint64_t deadline;
	int result=1;
	if(!d)return 1;
	if(!(fds=malloc((DHCPD_MAX_CLIENTS+DHCPD_MAX_SERVERS+1)*sizeof(*fds)))||
	   !(server_fd=malloc(DHCPD_MAX_SERVERS*sizeof(*server_fd)))){
		free(fds);free(d);
		return 1;
	}
	running=d;
	d->bus=d->events=d->control_events=d->control_shutdown=-1;
	d->parent_sub=-1;d->controller_tgid=0;d->controller_bus=0;
	for(size_t i=0;i<ARRAY_SIZE(d->clients);i++)
		d->clients[i].socket=d->clients[i].arp_socket=-1;
	for(size_t i=0;i<ARRAY_SIZE(d->servers);i++)
		d->servers[i].socket=d->servers[i].arp_socket=-1;
	if(argc!=5||strcmp(argv[1],"--parent-epoch")||
	   strcmp(argv[3],"--generation"))goto bad_argv;
	if(strlen(argv[2])!=32||!strcmp(argv[4],"0"))goto bad_argv;
	{
		char*end;unsigned long long generation=strtoull(argv[4],&end,10);
		if(*end||generation>INT_MAX)goto bad_argv;
		d->child_generation=generation;
	}
	strlcpy(d->epoch,argv[2],sizeof(d->epoch));
	if((d->bus=ipcbus_create())<0)goto done;
	if(ipcbus_set_policy(d->bus,DHCPD_BUS_PATH,NETD_DHCP_UID,-1)<0||
		ipcbus_set_mode(d->bus,0500)<0)goto done;
	d->events=ipcbus_create_channel(d->bus,DHCPD_BUS_PATH,"Events");
	d->control_events=ipcbus_create_channel(d->bus,DHCPD_CONTROL,"Events");
	if(d->events<0||d->control_events<0||
	   ipcbus_chmod(d->events,0444)<0||
	   ipcbus_chmod(d->control_events,0400)<0)goto done;
	for(size_t i=0;i<ARRAY_SIZE(methods);i++){
		int handle=ipcbus_create_method(d->bus,DHCPD_CONTROL,
			methods[i].name,methods[i].callback,d);
		if(handle<0||ipcbus_chmod(handle,0500)<0)goto done;
		if(!strcmp(methods[i].name,"Shutdown"))d->control_shutdown=handle;
	}
	if(ipcbus_watch_property(d->bus,DHCPD_PARENT_CHILD,"State",parent_event,d)<0)
		goto done;
	{
		int r=dhcpd_store_prepare();
		if(r)fprintf(stderr,"dhcpd: cannot prepare lease store: %s\n",strerror(r));
		if((r=dhcp_server_store_prepare()))
			fprintf(stderr,"dhcpd: cannot prepare server store: %s\n",
				strerror(r));
	}
	if(dhcpd_drop_privileges())goto done;
	{
		uint64_t heartbeat=child_hello(d);
		if(!heartbeat)goto done;
		deadline=net_now_ms()+heartbeat;
	}
	signal(SIGTERM,signal_stop);signal(SIGINT,signal_stop);
	signal(SIGPIPE,SIG_IGN);
	while(!d->stop){
		nfds_t count=1;
		uint64_t now;
		int timeout=1000;
		fds[0].fd=d->bus;fds[0].events=POLLIN;fds[0].revents=0;
		for(size_t i=0;i<d->nclients;i++)if(d->clients[i].socket>=0){
			fds[count].fd=d->clients[i].socket;
			fds[count].events=POLLIN;
			fds[count].revents=0;
			count++;
		}
		for(size_t i=0;i<d->nservers;i++){
			server_fd[i]=SIZE_MAX;
			if(!d->servers[i].running||d->servers[i].socket<0)continue;
			server_fd[i]=count;
			fds[count].fd=d->servers[i].socket;
			fds[count].events=POLLIN;
			fds[count].revents=0;
			count++;
		}
		now=net_now_ms();
		for(size_t i=0;i<d->nclients;i++){
			uint64_t next=dhcp_client_next_deadline(&d->clients[i]);
			uint64_t left;
			if(next==UINT64_MAX)continue;
			left=next<=now?0:next-now;
			if(left<INT_MAX&&(int)left<timeout)timeout=(int)left;
		}
		for(size_t i=0;i<d->nservers;i++)for(size_t j=0;
		    j<d->servers[i].npending;j++){
			uint64_t next=d->servers[i].pending[j].next_probe;
			uint64_t left=next<=now?0:next-now;
			if(left<INT_MAX&&(int)left<timeout)timeout=(int)left;
		}
		if(deadline<=now)timeout=0;
		else if(deadline-now<INT_MAX&&(int)(deadline-now)<timeout)
			timeout=(int)(deadline-now);
		if(poll(fds,count,timeout)<0&&errno!=EINTR)goto done;
		if(fds[0].revents&&ipcbus_poll(d->bus,0)<0&&errno!=EINTR)goto done;
		now=net_now_ms();
		for(size_t i=0;i<d->nclients;i++)
			if(dhcp_client_poll(d,&d->clients[i],now))
				dhcp_client_publish(d,&d->clients[i],"error");
		for(size_t i=0;i<d->nservers;i++){
			if(server_fd[i]!=SIZE_MAX&&(fds[server_fd[i]].revents&POLLIN))
				(void)dhcp_server_receive(d,&d->servers[i]);
			(void)dhcp_server_poll(d,&d->servers[i],now);
		}
		if(now>=deadline){
			ipcbus_value*args=ipcbus_value_map();
			if(args){
				ipcbus_value_set(args,"epoch",ipcbus_value_string(d->epoch));
				ipcbus_value_set(args,"child_generation",ipcbus_value_int(
					(int64_t)d->child_generation));
				ipcbus_value_set(args,"config_generation",ipcbus_value_int(
					(int64_t)d->config_generation));
				parent_call(d,"Heartbeat",args);
			}
			deadline=now+5000;
		}
		if(d->ready_pending){
			ipcbus_value*args=ipcbus_value_map();
			d->ready_pending=false;
			if(args){
				ipcbus_value_set(args,"epoch",ipcbus_value_string(d->epoch));
				ipcbus_value_set(args,"child_generation",ipcbus_value_int(
					(int64_t)d->child_generation));
				ipcbus_value_set(args,"config_generation",ipcbus_value_int(
					(int64_t)d->config_generation));
				parent_call(d,"Ready",args);
			}
		}
	}
	result=0;
	goto done;
bad_argv:
	fprintf(stderr,"usage: dhcpd --parent-epoch EPOCH --generation N\n");
	result=2;
done:
	for(size_t i=0;i<d->nclients;i++){
		if(d->clients[i].socket>=0)close(d->clients[i].socket);
		if(d->clients[i].arp_socket>=0)close(d->clients[i].arp_socket);
	}
	for(size_t i=0;i<d->nservers;i++){
		if(d->servers[i].socket>=0)close(d->servers[i].socket);
		if(d->servers[i].arp_socket>=0)close(d->servers[i].arp_socket);
	}
	if(d->bus>=0)ipcbus_destroy(d->bus);
	running=NULL;
	free(server_fd);
	free(fds);
	free(d);
	return result;
}
