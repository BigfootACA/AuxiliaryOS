/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<coro.h>
#include<sys/epoll.h>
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

static int dhcpd_fail(int error){
	errno=error;
	return -1;
}

static void parent_done(int bus,int async,const ipcbus_message*msg,void*data){
	dhcpd*d=data;
	(void)bus;(void)async;
	if(msg->type==IPCBUS_MSG_REPLY&&msg->error)d->stop=1;
}

static void parent_call(dhcpd*d,const char*name,ipcbus_value*args){
	if(ipcbus_call_method_async(d->bus,DHCPD_PARENT_CHILD,name,args,0,
		parent_done,d)<0)d->stop=1;
	ipcbus_value_free(args);
}

static int reply(ipcbus_call*call,const cJSON*value){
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

void dhcp_client_publish(dhcpd*d,dhcp_client*c,const char*kind){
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

static int start_client(dhcpd*d,ipcbus_view value){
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
	c->owner=d;
	if((r=create_client(d,c)))return r;
	if((r=dhcp_client_start(d,c)))return r;
	if((r=dhcp_client_worker_start(d,c))){
		dhcp_client_stop(d,c,false);
		return r;
	}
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

static int configure(dhcpd*d,ipcbus_call*call,ipcbus_view value){
	ipcbus_view clients=ipcbus_view_get(value,"clients");
	bool seen[DHCPD_MAX_CLIENTS]={0};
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
		if(!seen[i]&&dhcp_client_worker_stop(d,&d->clients[i],false))
			return error(call,errno,"stop client");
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

static int snapshot(dhcpd*d,ipcbus_call*call){
	cJSON*root=cJSON_CreateObject(),*clients=cJSON_CreateArray();
	char*text;size_t size=0;void*map=NULL;int fd,r;
	if(!root||!clients)return error(call,ENOMEM,"snapshot");
	for(size_t i=0;i<d->nclients;i++){
		dhcp_client*c=&d->clients[i];cJSON*item=cJSON_CreateObject();
		if(!item)continue;
		cJSON_AddStringToObject(item,"link",c->link);
		cJSON_AddStringToObject(item,"state",c->state);
		cJSON_AddNumberToObject(item,"attempt",c->attempts);
		cJSON_AddItemToArray(clients,item);
	}
	cJSON_AddItemToObject(root,"clients",clients);
	cJSON_AddItemToObject(root,"servers",cJSON_CreateArray());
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

static int control_method(dhcpd*d,const char*name,ipcbus_call*call,
	const ipcbus_message*msg){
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
		if(dhcp_client_worker_stop(d,c,release))
			return error(call,errno,"stop client");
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
		for(size_t i=0;i<d->nclients;i++)
			(void)dhcp_client_worker_stop(d,&d->clients[i],release);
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

typedef struct dhcpd_loop{
	dhcpd*d;
	uint64_t heartbeat;
}dhcpd_loop;

static int dhcpd_loop_main(void*arg){
	dhcpd_loop*loop=arg;
	dhcpd*d=loop->d;
	struct coro_fd*bus=NULL;
	uint64_t deadline=loop->heartbeat;
	int result=0,number=-1;
	if(coro_fd_adopt_event(d->bus,&bus)<0)return -errno;
	while(!d->stop){
		uint64_t now=net_now_ms();
		coro_deadline wait=coro_now()+(deadline<=now?0:
			(deadline-now)*1000000ULL);
		unsigned ready=0;
		int r=coro_wait_fd(bus,EPOLLIN,wait,&ready);
		if(r<0){
			if(errno==ECANCELED)break;
			if(errno==EINTR)continue;
			if(errno==ETIMEDOUT)r=0;
			else{result=errno;break;}
		}
		if(r>=0&&(ready&EPOLLIN)&&ipcbus_poll(d->bus,0)<0&&errno!=EINTR){
			result=errno;break;
		}
		now=net_now_ms();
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
		if(coro_checkpoint()<0){result=errno;break;}
	}
	int error=dhcp_client_workers_close(d);
	if(!result&&error!=ECANCELED)result=error;
	for(size_t i=0;i<d->nclients;i++)
		(void)dhcp_client_worker_stop(d,&d->clients[i],false);
	if(bus&&coro_fd_detach(bus,&number)<0)result=errno;
	return result?dhcpd_fail(result):0;
}

#ifdef CONFIG_SELFTEST
int dhcpd_test_loop(dhcpd*d){
	dhcpd_loop loop={.d=d,.heartbeat=net_now_ms()+5000};
	return dhcpd_loop_main(&loop);
}
#endif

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
	uint64_t deadline;
	int result=1;
	if(!d)return 1;
	running=d;
	d->bus=d->events=d->control_events=d->control_shutdown=-1;
	d->parent_sub=-1;d->controller_tgid=0;d->controller_bus=0;
	for(size_t i=0;i<ARRAY_SIZE(d->clients);i++)
		d->clients[i].socket=d->clients[i].arp_socket=-1;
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
	}
	if(dhcpd_drop_privileges())goto done;
	{
		ipcbus_value*args=ipcbus_value_map();ipcbus_result hello={0};
		int64_t controller_pid,controller_bus,heartbeat;
		if(!args)goto done;
		ipcbus_value_set(args,"epoch",ipcbus_value_string(d->epoch));
		ipcbus_value_set(args,"child_generation",ipcbus_value_int(
			(int64_t)d->child_generation));
		ipcbus_value_set(args,"version",ipcbus_value_int(1));
		if(ipcbus_call_method(d->bus,DHCPD_PARENT_CHILD,"Hello",args,&hello)<0){
			ipcbus_value_free(args);goto done;
		}
		ipcbus_value_free(args);
		if(hello.status<0||!ipcbus_view_int(ipcbus_view_get(hello.value,
			"controller_tgid"),&controller_pid)||
		   !ipcbus_view_int(ipcbus_view_get(hello.value,"controller_bus"),
			&controller_bus)||
		   !ipcbus_view_int(ipcbus_view_get(hello.value,"heartbeat_ms"),
			&heartbeat)||controller_pid!=getppid()||controller_bus<=0||
		   heartbeat<=0){
			ipcbus_result_release(d->bus,&hello);goto done;
		}
		d->controller_tgid=(pid_t)controller_pid;
		d->controller_bus=(uint64_t)controller_bus;
		deadline=net_now_ms()+(uint64_t)heartbeat;
		ipcbus_result_release(d->bus,&hello);
	}
	signal(SIGTERM,signal_stop);signal(SIGINT,signal_stop);
	signal(SIGPIPE,SIG_IGN);
	{
		coro_config config={
			.poller="poll",.max_tasks=DHCPD_MAX_CLIENTS+1,
			.max_stack_bytes=(DHCPD_MAX_CLIENTS+1)*CORO_STACK_DEFAULT,
			.stack_size=CORO_STACK_DEFAULT,
		};
		dhcpd_loop loop={.d=d,.heartbeat=deadline};
		result=coro_run(&config,dhcpd_loop_main,&loop)<0;
	}
	goto done;
bad_argv:
	fprintf(stderr,"usage: dhcpd --parent-epoch EPOCH --generation N\n");
	result=2;
done:
	for(size_t i=0;i<d->nclients;i++){
		if(d->clients[i].socket>=0)close(d->clients[i].socket);
		if(d->clients[i].arp_socket>=0)close(d->clients[i].arp_socket);
	}
	if(d->bus>=0)ipcbus_destroy(d->bus);
	running=NULL;
	free(d);
	return result;
}
