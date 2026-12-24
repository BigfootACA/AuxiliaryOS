/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<limits.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/param.h>
#include<sys/signalfd.h>
#include<sys/timerfd.h>
#include<time.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"dhcpd.h"

static const char*view_string(ipcbus_view value,const char*key){
	return ipcbus_view_string(ipcbus_view_get(value,key),NULL);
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
	cJSON_AddStringToObject(event,"kind",kind);
	if(c)cJSON_AddStringToObject(event,"link",c->link);
	if(c&&c->lease.id)cJSON_AddNumberToObject(event,"lease_id",c->lease.id);
	if(c)cJSON_AddNumberToObject(event,"client_generation",(double)c->client_generation);
	if(d->events>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);net_json_write(&w,event);
		ipcbus_send_channel_writer(d->events,&w);ipcbus_writer_fini(&w);
	}
	if(d->control_events>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);net_json_write(&w,event);
		ipcbus_send_channel_writer(d->control_events,&w);ipcbus_writer_fini(&w);
	}
	cJSON_Delete(event);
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
	int64_t ifindex,incarnation,mtu,timeout,generation,client;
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
	if(ipcbus_view_int(ipcbus_view_get(value,"client_generation"),&client)&&client>=0)
		c->client_generation=(uint64_t)client;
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
		}else if(server->configured){
			dhcp_server_stop(d,server,true);
			server->configured=false;
		}
	}
	d->config_generation=(uint64_t)generation;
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
	if(!net_policy_caller(call))return error(call,EACCES,"network policy belongs to netd");
	if(!strcmp(name,"Ping")){
		cJSON*answer=cJSON_CreateObject();
		int r;
		if(!answer)return error(call,ENOMEM,"ping");
		cJSON_AddBoolToObject(answer,"ready",true);
		cJSON_AddNumberToObject(answer,"pid",(double)getpid());
		cJSON_AddNumberToObject(answer,"config_generation",
			(double)d->config_generation);
		r=reply(call,answer);
		cJSON_Delete(answer);
		return r;
	}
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
CONTROL_METHOD(Ping)
CONTROL_METHOD(StartClient)
CONTROL_METHOD(StopClient)
CONTROL_METHOD(RenewClient)
CONTROL_METHOD(ApplyResult)
CONTROL_METHOD(Snapshot)
CONTROL_METHOD(Shutdown)

int dhcpd_wait_open(dhcpd*d){
	sigset_t signals;
	sigemptyset(&signals);
	sigaddset(&signals,SIGTERM);sigaddset(&signals,SIGINT);
	if(sigprocmask(SIG_BLOCK,&signals,NULL)<0)return errno;
	if((d->signal_fd=signalfd(-1,&signals,SFD_CLOEXEC|SFD_NONBLOCK))<0)
		return errno;
	/* The deadlines count suspended time, which a poll timeout does not. */
	d->timer_fd=timerfd_create(CLOCK_BOOTTIME,TFD_CLOEXEC|TFD_NONBLOCK);
	return d->timer_fd<0?errno:0;
}

void dhcpd_wait_close(dhcpd*d){
	if(d->signal_fd>=0)close(d->signal_fd);
	if(d->timer_fd>=0)close(d->timer_fd);
	d->signal_fd=d->timer_fd=-1;
}

static uint64_t next_deadline(const dhcpd*d){
	uint64_t next=d->store_dirty?d->store_due_ms:UINT64_MAX;
	for(size_t i=0;i<d->nclients;i++)
		next=MIN(next,dhcp_client_next_deadline(&d->clients[i]));
	for(size_t i=0;i<d->nservers;i++)
		next=MIN(next,dhcp_server_next_deadline(&d->servers[i]));
	return next;
}

static int arm_timer(const dhcpd*d,uint64_t next){
	struct itimerspec timer={0};
	if(next!=UINT64_MAX){
		/* An all zero time would disarm the timer. */
		next=MAX(next,1U);
		timer.it_value.tv_sec=(time_t)(next/1000);
		timer.it_value.tv_nsec=(long)(next%1000)*1000000;
	}
	return timerfd_settime(d->timer_fd,TFD_TIMER_ABSTIME,&timer,NULL)<0?
		errno:0;
}

static size_t watch_fd(dhcpd_watch*watch,nfds_t*count,int fd){
	watch->fds[*count]=(struct pollfd){.fd=fd,.events=POLLIN};
	return (*count)++;
}

/* Sleeps until a descriptor or a deadline has work, then does that work. */
int dhcpd_turn(dhcpd*d,dhcpd_watch*watch){
	struct pollfd*fds=watch->fds;
	nfds_t count=0;
	size_t watched_servers=d->nservers;
	size_t bus=watch_fd(watch,&count,d->bus);
	size_t stop=watch_fd(watch,&count,d->signal_fd);
	uint64_t now;
	int r;
	(void)watch_fd(watch,&count,d->timer_fd);
	for(size_t i=0;i<d->nclients;i++)if(d->clients[i].socket>=0)
		(void)watch_fd(watch,&count,d->clients[i].socket);
	for(size_t i=0;i<watched_servers;i++){
		dhcp_server*server=&d->servers[i];
		watch->server_fd[i]=server->running&&server->socket>=0?
			watch_fd(watch,&count,server->socket):SIZE_MAX;
	}
	if((r=arm_timer(d,next_deadline(d))))return r;
	if(poll(fds,count,-1)<0)return errno==EINTR?0:errno;
	if(fds[stop].revents){
		d->stop=1;
		return 0;
	}
	if(fds[bus].revents&&ipcbus_poll(d->bus,0)<0&&errno!=EINTR)return errno;
	now=net_now_ms();
	for(size_t i=0;i<d->nclients;i++)
		if(dhcp_client_poll(d,&d->clients[i],now))
			dhcp_client_publish(d,&d->clients[i],"error");
	for(size_t i=0;i<d->nservers;i++){
		dhcp_server*server=&d->servers[i];
		size_t at=i<watched_servers?watch->server_fd[i]:SIZE_MAX;
		/* Control calls can add or replace a server after poll. */
		if(at<count&&server->running&&fds[at].fd==server->socket&&
		   fds[at].revents)
			(void)dhcp_server_receive(d,server);
		(void)dhcp_server_poll(d,server,now);
	}
	(void)dhcp_server_store_flush(d,now);
	return 0;
}

static int startup_ready(void){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	long fd;
	if(!text||!*text)return 0;
	fd=strtol(text,&end,10);
	if(*end||fd<0||fd>INT_MAX)return EINVAL;
	if(write((int)fd,"OK\n",3)!=3)return errno;
	close((int)fd);
	return 0;
}

int dhcpd_main(int argc,char**argv){
	static const struct{
		const char*name;
		ipcbus_method_cb callback;
	}methods[]={
		{"Configure",control_Configure},
		{"Ping",control_Ping},
		{"StartClient",control_StartClient},
		{"StopClient",control_StopClient},
		{"RenewClient",control_RenewClient},
		{"ApplyResult",control_ApplyResult},
		{"Snapshot",control_Snapshot},
		{"Shutdown",control_Shutdown},
	};
	dhcpd*d=calloc(1,sizeof(*d));
	dhcpd_watch*watch=malloc(sizeof(*watch));
	int result=1;
	(void)argv;
	if(argc!=1){
		fprintf(stderr,"usage: dhcpd\n");
		free(watch);free(d);
		return 2;
	}
	if(!d||!watch){free(watch);free(d);return 1;}
	d->bus=d->events=d->control_events=d->control_shutdown=-1;
	d->signal_fd=d->timer_fd=-1;
	for(size_t i=0;i<ARRAY_SIZE(d->clients);i++)
		d->clients[i].socket=d->clients[i].arp_socket=-1;
	for(size_t i=0;i<ARRAY_SIZE(d->servers);i++)
		d->servers[i].socket=d->servers[i].arp_socket=-1;
	if((d->bus=ipcbus_import_service())<0)goto done;
	if(ipcbus_set_mode(d->bus,0500)<0)goto done;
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
	{
		int r=dhcpd_store_prepare();
		if(r)fprintf(stderr,"dhcpd: cannot prepare lease store: %s\n",strerror(r));
		if((r=dhcp_server_store_prepare()))
			fprintf(stderr,"dhcpd: cannot prepare server store: %s\n",
				strerror(r));
	}
	signal(SIGPIPE,SIG_IGN);
	if((result=dhcpd_wait_open(d))||(result=startup_ready()))goto done;
	while(!d->stop)if((result=dhcpd_turn(d,watch)))goto done;
	result=0;
	goto done;
done:
	(void)dhcp_server_store_flush(d,UINT64_MAX);
	for(size_t i=0;i<d->nclients;i++){
		if(d->clients[i].socket>=0)close(d->clients[i].socket);
		if(d->clients[i].arp_socket>=0)close(d->clients[i].arp_socket);
	}
	for(size_t i=0;i<d->nservers;i++){
		if(d->servers[i].socket>=0)close(d->servers[i].socket);
		if(d->servers[i].arp_socket>=0)close(d->servers[i].arp_socket);
	}
	if(d->bus>=0)ipcbus_destroy(d->bus);
	dhcpd_wait_close(d);
	free(watch);
	free(d);
	return result;
}
