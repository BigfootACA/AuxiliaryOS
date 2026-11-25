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
	cJSON_AddBoolToObject(state,"ready",n->dhcpd.ready);
	for(size_t i=0;i<n->nconnections;i++)
		if(n->connections[i].dhcp_started)
			cJSON_AddItemToArray(clients,cJSON_CreateString(
				n->connections[i].link));
	cJSON_AddItemToObject(state,"clients",clients);
	cJSON_AddItemToObject(state,"servers",netd_dhcp_servers_json(n));
	{
		cJSON*problem=cJSON_CreateObject();
		cJSON_AddNumberToObject(problem,"code",n->dhcpd.last_error[0]?EIO:0);
		cJSON_AddStringToObject(problem,"name",n->dhcpd.last_error[0]?
			"Failed":"None");
		cJSON_AddStringToObject(problem,"message",n->dhcpd.last_error);
		cJSON_AddItemToObject(state,"last_error",problem);
	}
	if(n->dhcp_state>=0)netd_set_property(n,n->dhcp_state,state);
	cJSON_Delete(state);
}

static uint64_t netd_next_timer(netd*n,uint64_t start_deadline){
	uint64_t now=net_now_ms(),deadline=0;
	if(!n->ready)deadline=start_deadline;
	if(!n->dhcpd.ready&&!n->dhcpd.ping_pending&&
		(!deadline||n->dhcpd.ping_due_ms<deadline))
		deadline=n->dhcpd.ping_due_ms?:now;
	if(!n->dnsd.ready&&!n->dnsd.ping_pending&&
		(!deadline||n->dnsd.ping_due_ms<deadline))
		deadline=n->dnsd.ping_due_ms?:now;
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		if(c->lease_expire_ms&&(!deadline||c->lease_expire_ms<deadline))
			deadline=c->lease_expire_ms;
	}
	return deadline;
}

static void netd_arm_timer(netd*n,uint64_t start_deadline){
	struct itimerspec timer={0};
	uint64_t deadline,now,delta;
	if(n->timer_fd<0)return;
	deadline=netd_next_timer(n,start_deadline);
	if(deadline){
		now=net_now_ms();
		delta=deadline>now?deadline-now:1;
		timer.it_value.tv_sec=(time_t)(delta/1000U);
		timer.it_value.tv_nsec=(long)(delta%1000U)*1000000L;
	}
	(void)timerfd_settime(n->timer_fd,0,&timer,NULL);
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
	n->modemd_watch=-1;
	n->root_events=-1;
	netd_validate_init(n);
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
	if((n->bus=ipcbus_import_service())<0){result=errno;goto done;}
	STAGE("config");
	if((result=netd_config_load(n)))goto done;
	STAGE("service state");
	if((result=netd_prepare_state()))goto done;
	STAGE("bus objects");
	if((result=netd_bus_init(n)))goto done;
	STAGE("modem helper");
	if((result=netd_service_watch_modem(n)))goto done;
	STAGE("profiles");
	for(size_t i=0;i<n->nprofiles;i++)
		if(n->profiles[i].summary_prop<0&&
		   (result=netd_profile_create_objects(n,&n->profiles[i])))goto done;
	if((result=netd_publish_profiles(n)))goto done;
	STAGE("kernel events");
	if((result=netd_subscribe_kernel(n,NETD_KERNEL_BUS)))goto done;
	STAGE("kernel snapshot");
	if((result=netd_snapshot(n)))goto done;
	if((result=netd_wifi_poll(n)))goto done;
	STAGE("kernel owner");
	if((result=owner_acquire(n)))goto done;
	STAGE("signals");
	sigemptyset(&signals);sigaddset(&signals,SIGTERM);sigaddset(&signals,SIGINT);
	sigprocmask(SIG_BLOCK,&signals,NULL);
	if((n->signal_fd=signalfd(-1,&signals,SFD_CLOEXEC|SFD_NONBLOCK))<0){
		result=errno;goto done;
	}
	if((n->timer_fd=timerfd_create(CLOCK_BOOTTIME,
		TFD_CLOEXEC|TFD_NONBLOCK))<0){result=errno;goto done;}
	start_deadline=net_now_ms()+8000;
	STAGE("timers");
	netd_arm_timer(n,start_deadline);
	STAGE("loop");
	while(!n->stop){
		short validate_events=0;
		int validate_fd=netd_validate_poll_fd(n,&validate_events);
		struct pollfd fds[]={
			{.fd=n->bus,.events=POLLIN},
			{.fd=n->signal_fd,.events=POLLIN},
			{.fd=n->timer_fd,.events=POLLIN},
			{.fd=validate_fd,.events=validate_events},
		};
		int timeout=INT_MAX;
		int r;
		if(n->resnapshot_deadline){
			int64_t now=net_now_ms();
			timeout=n->resnapshot_deadline<=now?0:
				(int)MIN(n->resnapshot_deadline-now,(uint64_t)INT_MAX);
		}
		timeout=netd_validate_poll_timeout(n,timeout);
		r=poll(fds,ARRAY_SIZE(fds),timeout);
		if(r<0&&errno!=EINTR){result=errno;goto done;}
		if(fds[0].revents&POLLIN){
			if(ipcbus_poll(n->bus,0)<0&&errno!=EINTR){result=errno;goto done;}
			(void)netd_service_poll(n);
			(void)netd_subscribe_dhcp(n);
			dhcp_state_publish(n);
		}
		netd_owner_reap(n);
		if(n->resnapshot_deadline&&net_now_ms()>=n->resnapshot_deadline){
			n->resnapshot_deadline=0;
			r=netd_subscribe_kernel(n,NETD_KERNEL_BUS);
			if(!r)r=netd_snapshot(n);
			if(!r)r=netd_wifi_poll(n);
			if(r){
				uint64_t backoff=n->resnapshot_backoff_ms?
					MIN(n->resnapshot_backoff_ms*2,1000U):50U;
				if(!n->resnapshot_backoff_ms)
					fprintf(stderr,"netd: snapshot refresh failed: %s\n",
						strerror(r));
				n->resnapshot_backoff_ms=backoff;
				n->resnapshot_deadline=net_now_ms()+backoff;
			}else{
				n->resnapshot_backoff_ms=0;
				(void)netd_reconcile(n);
			}
		}
		if(fds[1].revents&POLLIN){
			struct signalfd_siginfo info;
			while(read(n->signal_fd,&info,sizeof(info))==(ssize_t)sizeof(info)){
				n->stop=1;
			}
		}
		if(fds[2].revents&POLLIN){
			uint64_t ticks;
			while(read(n->timer_fd,&ticks,sizeof(ticks))==(ssize_t)sizeof(ticks))
				(void)netd_service_poll(n);
			(void)netd_validate_tick(n);
			/* Some drivers change carrier without a link event. */
			(void)netd_snapshot(n);
			(void)netd_reconcile(n);
			dhcp_state_publish(n);
			(void)netd_subscribe_dhcp(n);
			{
				bool all_ready=n->dhcpd.ready&&n->dnsd.ready;
				bool settled=all_ready||net_now_ms()>start_deadline;
				const char*problem=n->dhcpd.last_error[0]?
					n->dhcpd.last_error:n->dnsd.last_error;
				if(!ready&&settled){
					n->degraded=!all_ready;
					if(netd_reconcile(n))n->degraded=true;
					if(n->startup_fd>=0){
						if(write(n->startup_fd,"OK\n",3)!=3){result=EIO;goto done;}
						close(n->startup_fd);n->startup_fd=-1;
					}
					n->ready=true;
					(void)netd_publish_state(n);
					netd_event(n,"ready",NETD_BUS_PATH,NULL,
						n->degraded?problem:NULL);
					ready=1;
				}
			}
			netd_arm_timer(n,start_deadline);
		}
		netd_validate_wake(n,validate_fd,fds[3].revents);
		if(n->dhcp_state>=0&&n->dhcpd.ready)dhcp_state_publish(n);
	}
	result=0;
done:
	netd_validate_stop(n);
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
		netd_dns_restore(n);
		netd_dns_sockets_close(n);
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
