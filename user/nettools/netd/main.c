/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/random.h>
#include<sys/signalfd.h>
#include<sys/stat.h>
#include<sys/timerfd.h>
#include<time.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

static void kernel_event(int bus,int sub,const ipcbus_message*msg,void*data){
	netd*n=data;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_EVENT||msg->type==IPCBUS_MSG_LOST)
		n->resnapshot_deadline=net_now_ms()+50;
}

static void dhcp_event(int bus,int sub,const ipcbus_message*msg,void*data){
	netd*n=data;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_EVENT)
		netd_dhcp_handle_event(n,msg->bus,msg->value);
}

static int epoch(char*out,size_t size){
	uint8_t bytes[16];
	static const char hex[]="0123456789abcdef";
	if(getrandom(bytes,sizeof(bytes),0)!=(ssize_t)sizeof(bytes))return errno;
	if(size<33)return ENOSPC;
	for(size_t i=0;i<sizeof(bytes);i++){
		out[i*2]=hex[bytes[i]>>4];out[i*2+1]=hex[bytes[i]&15];
	}
	out[32]=0;
	return 0;
}

static int owner_acquire(netd*n){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	const char*owner;
	int r;
	if(!args)return ENOMEM;
	ipcbus_value_set(args,"label",ipcbus_value_string("netd"));
	if(ipcbus_call_method(n->bus,NETD_KERNEL_BUS,"AcquireOwner",args,
		&result)<0)r=errno;
	else if(result.status<0)r=-result.status;
	else{
		owner=ipcbus_view_string(ipcbus_view_get(result.value,"owner"),NULL);
		if(!owner||!*owner||strlen(owner)>=sizeof(n->owner_id))r=EINVAL;
		else{strlcpy(n->owner_id,owner,sizeof(n->owner_id));r=0;}
	}
	ipcbus_value_free(args);
	ipcbus_result_release(n->bus,&result);
	return r;
}

static void owner_release(netd*n){
	ipcbus_value*args;
	if(!n->owner_id[0])return;
	args=ipcbus_value_map();
	if(args){
		ipcbus_value_set(args,"owner",ipcbus_value_string(n->owner_id));
		(void)net_bus_call(n->bus,NETD_KERNEL_BUS,"ReleaseOwner",args,NULL);
		ipcbus_value_free(args);
	}
	n->owner_id[0]=0;
}

static void dhcp_state_publish(netd*n){
	cJSON*state=cJSON_CreateObject(),*clients=cJSON_CreateArray();
	if(!state)return;
	cJSON_AddBoolToObject(state,"ready",!strcmp(n->children[NETD_CHILD_DHCPD].state,"ready"));
	for(size_t i=0;i<n->nconnections;i++)
		if(n->connections[i].dhcp_started)
			cJSON_AddItemToArray(clients,cJSON_CreateString(
				n->connections[i].link));
	cJSON_AddItemToObject(state,"clients",clients);
	cJSON_AddItemToObject(state,"servers",netd_dhcp_servers_json(n));
	{
		cJSON*problem=cJSON_CreateObject();
		cJSON_AddNumberToObject(problem,"code",n->children[NETD_CHILD_DHCPD].last_error[0]?EIO:0);
		cJSON_AddStringToObject(problem,"name",n->children[NETD_CHILD_DHCPD].last_error[0]?
			"Failed":"None");
		cJSON_AddStringToObject(problem,"message",n->children[NETD_CHILD_DHCPD].last_error);
		cJSON_AddItemToObject(state,"last_error",problem);
	}
	if(n->dhcp_state>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);net_json_write(&w,state);
		ipcbus_property_set_writer(n->dhcp_state,&w);ipcbus_writer_fini(&w);
	}
	cJSON_Delete(state);
}

static int subscribe_dhcp(netd*n){
	if(n->dhcp_sub>=0||!n->children[NETD_CHILD_DHCPD].pid||!n->children[NETD_CHILD_DHCPD].bus)return 0;
	n->dhcp_sub=ipcbus_subscribe(n->bus,NETD_BUS_PATH"/Dhcp","Events",
		dhcp_event,n);
	return n->dhcp_sub<0?(errno==ENOENT?0:errno):0;
}

int netd_main(int argc,char**argv){
	netd*n;
	sigset_t signals;
	struct rlimit core={0};
	uint64_t start_deadline;
	const char*stage="start";
	int result=1,ready=0;
#define STAGE(_name) do{ \
	stage=(_name); \
}while(0)
	(void)argv;
	if(argc!=1){fprintf(stderr,"usage: netd\n");return 2;}
	if(geteuid()){fprintf(stderr,"netd: root is required\n");return 1;}
	n=calloc(1,sizeof(*n));
	if(!n)return 1;
	n->bus=n->signal_fd=n->timer_fd=n->startup_fd=-1;
	n->kernel_sub=n->dhcp_sub=n->dhcp_state=-1;
	n->root_events=-1;
	for(unsigned i=0;i<NETD_CHILD_COUNT;i++){
		n->children[i].state_prop=n->children[i].events=-1;
		n->children[i].hello=n->children[i].ready=-1;
		n->children[i].heartbeat=n->children[i].report=-1;
	}
	for(size_t i=0;i<ARRAY_SIZE(n->owners);i++)n->owners[i].pidfd=-1;
	{
		const char*ready_fd=getenv("ESYSMGR_STARTUP_FD");
		if(ready_fd&&*ready_fd){
			char*end;long fd=strtol(ready_fd,&end,10);
			if(*end||fd<0||fd>INT_MAX){result=EINVAL;goto done;}
			n->startup_fd=(int)fd;
		}
	}
	umask(0077);
	(void)setrlimit(RLIMIT_CORE,&core);
	(void)prctl(PR_SET_DUMPABLE,0UL,0UL,0UL,0UL);
	STAGE("epoch");
	if((result=epoch(n->epoch,sizeof(n->epoch))))goto done;
	STAGE("bus");
	if((n->bus=ipcbus_create())<0){result=errno;goto done;}
	STAGE("config");
	if((result=netd_config_load(n)))goto done;
	STAGE("bus objects");
	if((result=netd_bus_init(n)))goto done;
	STAGE("supervisor");
	if((result=netd_supervisor_init(n)))goto done;
	STAGE("profiles");
	for(size_t i=0;i<n->nprofiles;i++)
		if(n->profiles[i].summary_prop<0&&
		   (result=netd_profile_create_objects(n,&n->profiles[i])))goto done;
	if((result=netd_publish_profiles(n)))goto done;
	STAGE("kernel snapshot");
	if((result=netd_snapshot(n)))goto done;
	STAGE("kernel owner");
	if((result=owner_acquire(n)))goto done;
	STAGE("kernel events");
	n->kernel_sub=ipcbus_subscribe(n->bus,NETD_KERNEL_BUS,"Events",
		kernel_event,n);
	if(n->kernel_sub<0&&errno!=ENOENT){result=errno;goto done;}
	STAGE("dhcpd");
	if((result=netd_dhcp_start(n)))goto done;
	dhcp_state_publish(n);
	STAGE("dnsd");
	if((result=netd_dns_start(n)))goto done;
	STAGE("signals");
	sigemptyset(&signals);sigaddset(&signals,SIGTERM);sigaddset(&signals,SIGINT);
	sigaddset(&signals,SIGCHLD);sigprocmask(SIG_BLOCK,&signals,NULL);
	if((n->signal_fd=signalfd(-1,&signals,SFD_CLOEXEC|SFD_NONBLOCK))<0){
		result=errno;goto done;
	}
	if((n->timer_fd=timerfd_create(CLOCK_BOOTTIME,
		TFD_CLOEXEC|TFD_NONBLOCK))<0){result=errno;goto done;}
	STAGE("timers");
	{
		struct itimerspec timer={.it_value={.tv_sec=1,.tv_nsec=0},
			.it_interval={.tv_sec=1,.tv_nsec=0}};
		if(timerfd_settime(n->timer_fd,0,&timer,NULL)<0){result=errno;goto done;}
	}
	STAGE("loop");
	start_deadline=net_now_ms()+8000;
	while(!n->stop){
		struct pollfd fds[]={
			{.fd=n->bus,.events=POLLIN},
			{.fd=n->signal_fd,.events=POLLIN},
			{.fd=n->timer_fd,.events=POLLIN},
		};
		int timeout=1000;
		int r;
		if(n->resnapshot_deadline){
			int64_t now=net_now_ms();
			timeout=n->resnapshot_deadline<=now?0:
				(int)MIN(n->resnapshot_deadline-now,1000);
		}
		r=poll(fds,ARRAY_SIZE(fds),timeout);
		if(r<0&&errno!=EINTR){result=errno;goto done;}
		if(fds[0].revents&POLLIN){
			if(ipcbus_poll(n->bus,0)<0&&errno!=EINTR){result=errno;goto done;}
			dhcp_state_publish(n);
		}
		netd_owner_reap(n);
		if(n->resnapshot_deadline&&net_now_ms()>=n->resnapshot_deadline){
			n->resnapshot_deadline=0;
			(void)netd_snapshot(n);
			(void)netd_reconcile(n);
		}
		if(fds[1].revents&POLLIN){
			struct signalfd_siginfo info;
			while(read(n->signal_fd,&info,sizeof(info))==(ssize_t)sizeof(info)){
				if(info.ssi_signo==SIGCHLD)netd_supervisor_signal(n);
				else n->stop=1;
			}
		}
		if(fds[2].revents&POLLIN){
			uint64_t ticks;
			while(read(n->timer_fd,&ticks,sizeof(ticks))==(ssize_t)sizeof(ticks))
				netd_supervisor_poll(n,0);
			(void)netd_wifi_poll(n);
			(void)netd_reconcile(n);
			dhcp_state_publish(n);
			(void)subscribe_dhcp(n);
				bool settled=true,all_ready=true;
				const char*problem=NULL;
				for(unsigned i=0;i<NETD_CHILD_COUNT;i++){
					if(strcmp(n->children[i].state,"ready"))all_ready=false;
					if(strcmp(n->children[i].state,"ready")&&
					   strcmp(n->children[i].state,"failed")&&
					   !(n->children[i].pid&&net_now_ms()>start_deadline))
						settled=false;
					if(!problem&&strcmp(n->children[i].state,"ready")&&
					   n->children[i].last_error[0])
						problem=n->children[i].last_error;
				}
				if(!ready&&settled){
					n->degraded=!all_ready;
					if(n->startup_fd>=0){
						if(write(n->startup_fd,"OK\n",3)!=3){result=EIO;goto done;}
					close(n->startup_fd);n->startup_fd=-1;
				}
				if((result=netd_reconcile(n)))goto done;
					n->ready=true;
					(void)netd_publish_state(n);
					netd_event(n,"ready",NETD_BUS_PATH,NULL,
						n->degraded?problem:NULL);
					ready=1;
				}
		}
		if(n->dhcp_state>=0&&n->children[NETD_CHILD_DHCPD].bus&&
		   !strcmp(n->children[NETD_CHILD_DHCPD].state,"ready"))dhcp_state_publish(n);
	}
	result=0;
done:
	if(result){
		fprintf(stderr,"netd: %s: %s",stage,strerror(result));
		if(n->last_error[0])fprintf(stderr," (%s)",n->last_error);
		fputc('\n',stderr);
	}
	if(!result){
		n->stop=1;
		(void)netd_publish_state(n);
		for(size_t i=0;i<n->nconnections;i++)
			if(strcmp(n->connections[i].state,"disconnected"))
			(void)netd_stop_connection(n,&n->connections[i],true,NULL,0);
		(void)netd_dhcp_stop(n,true);
		(void)netd_dns_stop(n);
		netd_dns_restore(n);
		owner_release(n);
	}
	if(n->startup_fd>=0)close(n->startup_fd);
	if(n->signal_fd>=0)close(n->signal_fd);
	if(n->timer_fd>=0)close(n->timer_fd);
	if(n->bus>=0)ipcbus_destroy(n->bus);
	cJSON_Delete(n->config);
	free(n);
#undef STAGE
	return result;
}
