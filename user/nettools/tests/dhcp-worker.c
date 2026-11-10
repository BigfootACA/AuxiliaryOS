/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<sys/socket.h>
#include<sys/wait.h>
#include<unistd.h>
#include"../dhcpd/dhcpd.h"
#include"tests.h"

#define DHCP_TEST_CLIENTS DHCPD_MAX_CLIENTS

extern int dhcpd_test_loop(dhcpd*d);
#ifdef CONFIG_SELFTEST
extern unsigned dhcp_test_sent_requests;
#endif

static dhcp_client*race_client;
static bool race_hook_armed;

static int bus_worker(void*arg){
	return dhcpd_test_loop(arg);
}

static void close_pair(int pair[2]){
	if(pair[0]>=0)close(pair[0]);
	if(pair[1]>=0)close(pair[1]);
	pair[0]=pair[1]=-1;
}

static int cancel_bus(void*arg){
	(void)arg;
	static dhcpd owner;
	memset(&owner,0,sizeof(owner));
	owner.bus=owner.events=owner.control_events=-1;
	int pair[2]={-1,-1};
	if(pipe2(pair,O_CLOEXEC|O_NONBLOCK)<0)return -1;
	owner.bus=pair[0];
	coro_scope*scope=coro_scope_open(CORO_NEVER);
	if(!scope||coro_spawn(scope,NULL,bus_worker,&owner,NULL)<0)goto fail;
	if(coro_yield()<0)goto fail;
	coro_scope_cancel(scope);
	int result=coro_scope_join(scope);
	if(coro_scope_close(scope)<0)result=-1;
	scope=NULL;
	coro_fd*event;
	if(coro_fd_adopt_event(pair[0],&event)<0)result=-1;
	else if(coro_fd_detach(event,&pair[0])<0)result=-1;
	close_pair(pair);
	return result;
fail:
	if(scope)coro_scope_close(scope);
	close_pair(pair);
	return -1;
}

static bool bus_cancels(void){
	pid_t child=fork();
	if(child<0)return false;
	if(!child)_exit(coro_run(NULL,cancel_bus,NULL)!=0);
	for(unsigned i=0;i<200;i++){
		int status;
		pid_t waited=waitpid(child,&status,WNOHANG);
		if(waited==child)return WIFEXITED(status)&&WEXITSTATUS(status)==0;
		if(waited<0&&errno!=EINTR)return false;
		usleep(10000);
	}
	kill(child,SIGKILL);
	while(waitpid(child,NULL,0)<0&&errno==EINTR);
	return false;
}

static void init_owner(dhcpd*owner){
	memset(owner,0,sizeof(*owner));
	owner->bus=owner->events=owner->control_events=-1;
}

static void init_client(dhcpd*owner,dhcp_client*client,int pair[2]){
	memset(client,0,sizeof(*client));
	client->owner=owner;
	client->socket=pair[0];
	client->arp_socket=-1;
	client->hardware_len=6;
	client->started=true;
	client->lease_valid=true;
	client->lease.address_raw=0xc000020aU;
	client->lease.prefix=24;
	client->lease.server_raw=0xc0000201U;
	uint64_t now=net_now_ms();
	client->lease.renew_ms=now+600000;
	client->lease.rebind_ms=now+1200000;
	client->lease.expire_ms=now+2400000;
	strlcpy(client->link,"test0",sizeof(client->link));
	strlcpy(client->state,"bound",sizeof(client->state));
}

static int wait_adopted(dhcp_client*client){
	for(unsigned i=0;i<64&&!client->packet;i++)if(coro_yield()<0)return -1;
	return client->packet?0:-1;
}

#ifdef CONFIG_SELFTEST
static void renew_in_wait_window(void){
	if(!race_hook_armed)return;
	race_hook_armed=false;
	(void)dhcp_client_renew(race_client);
}
#endif

static int renew_root(void*arg){
	static dhcpd owner;
	static dhcp_client client;
	struct test_result*r=arg;
	int pair[2]={-1,-1};
	coro_deadline until;
#ifdef CONFIG_SELFTEST
	coro_test_wait_hook=NULL;
#endif
	race_hook_armed=false;
	init_owner(&owner);
	if(socketpair(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0,pair)<0)return -1;
	init_client(&owner,&client,pair);
#ifdef CONFIG_SELFTEST
	dhcp_test_sent_requests=0;
#endif
	if(dhcp_client_worker_start(&owner,&client))goto fail;
	if(wait_adopted(&client)<0)goto fail;
	if(coro_yield()<0)goto fail;
	if(dhcp_client_renew(&client))goto fail;
	until=coro_now()+2000000000ULL;
	while(coro_now()<until&&!client.renew_attempts)
		if(coro_sleep_until(coro_now()+50000000ULL)<0)goto fail;
	test_check(r,client.renew_attempts>0,
		"a renewal wakes the sleeping DHCP worker to send its request");
#ifdef CONFIG_SELFTEST
	test_check(r,dhcp_test_sent_requests==1,
		"one renewal sends exactly one DHCP request");
	dhcp_test_sent_requests=0;
#endif
	if(dhcp_client_renew(&client)||dhcp_client_renew(&client))goto fail;
	if(coro_sleep_until(coro_now()+200000000ULL)<0)goto fail;
#ifdef CONFIG_SELFTEST
	test_check(r,dhcp_test_sent_requests<=1,
		"repeated renewals keep at most one pending request");
#endif
	if(dhcp_client_worker_stop(&owner,&client,false))goto fail;
	test_check(r,!client.packet&&client.socket==-1&&!client.worker,
		"stopping a worker releases its packet descriptor exactly once");
	close_pair(pair);
	return dhcp_client_workers_close(&owner)?-1:0;
fail:
	(void)dhcp_client_worker_stop(&owner,&client,false);
	close_pair(pair);
	(void)dhcp_client_workers_close(&owner);
	return -1;
}

static int reap_root(void*arg){
	static dhcpd owner;
	static dhcp_client client;
	struct test_result*r=arg;
	int pair[2]={-1,-1};
#ifdef CONFIG_SELFTEST
	coro_test_wait_hook=NULL;
#endif
	race_hook_armed=false;
	init_owner(&owner);
	if(socketpair(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0,pair)<0)return -1;
	init_client(&owner,&client,pair);
	client.lease.renew_ms=0;
	client.lease.rebind_ms=0;
	client.lease.expire_ms=0;
	client.lease.infinite=true;
	if(dhcp_client_worker_start(&owner,&client))goto fail;
	if(wait_adopted(&client)<0)goto fail;
	if(coro_yield()<0)goto fail;
	if(dhcp_client_worker_stop(&owner,&client,false))goto fail;
	test_check(r,!client.packet&&!client.worker&&!client.worker_running,
		"cancel and timeout paths release their coroutine scope");
	close_pair(pair);
	return dhcp_client_workers_close(&owner)?-1:0;
fail:
	(void)dhcp_client_worker_stop(&owner,&client,false);
	close_pair(pair);
	(void)dhcp_client_workers_close(&owner);
	return -1;
}

static int race_root(void*arg){
	static dhcpd owner;
	static dhcp_client client;
	struct test_result*r=arg;
	int pair[2]={-1,-1};
	coro_deadline until;
	init_owner(&owner);
	if(socketpair(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0,pair)<0)return -1;
	init_client(&owner,&client,pair);
	race_client=&client;
#ifdef CONFIG_SELFTEST
	race_hook_armed=true;
	coro_test_wait_hook=renew_in_wait_window;
#endif
	if(dhcp_client_worker_start(&owner,&client))goto fail;
	until=coro_now()+2000000000ULL;
	while(coro_now()<until&&!client.renew_attempts)
		if(coro_sleep_until(coro_now()+50000000ULL)<0)goto fail;
#ifdef CONFIG_SELFTEST
	coro_test_wait_hook=NULL;
#endif
	test_check(r,client.renew_attempts>0,
		"a renew before the worker waits still rechecks client state");
	if(dhcp_client_worker_stop(&owner,&client,false))goto fail;
	close_pair(pair);
	return dhcp_client_workers_close(&owner)?-1:0;
fail:
#ifdef CONFIG_SELFTEST
	coro_test_wait_hook=NULL;
#endif
	(void)dhcp_client_worker_stop(&owner,&client,false);
	close_pair(pair);
	(void)dhcp_client_workers_close(&owner);
	return -1;
}

static int run_root(coro_fn fn,struct test_result*r){
	coro_config config={.max_tasks=8,
		.max_stack_bytes=8*CORO_STACK_DEFAULT,
		.stack_size=CORO_STACK_DEFAULT};
	return coro_run(&config,fn,r)<0?-1:0;
}

static bool renew_wakes_worker(void){
	struct test_result r={0};
	return !run_root(renew_root,&r)&&!r.failed;
}

static bool reaps_worker_scope(void){
	struct test_result r={0};
	return !run_root(reap_root,&r)&&!r.failed;
}

static bool renew_before_wait(void){
	struct test_result r={0};
	return !run_root(race_root,&r)&&!r.failed;
}

static int worker_root(void*arg){
	static dhcpd owner;
	static dhcp_client clients[DHCP_TEST_CLIENTS];
	int pairs[DHCP_TEST_CLIENTS][2];
	struct test_result*r=arg;
	unsigned started=0;
	unsigned adopted=0;
#ifdef CONFIG_SELFTEST
	coro_test_wait_hook=NULL;
#endif
	race_hook_armed=false;
	for(unsigned i=0;i<DHCP_TEST_CLIENTS;i++)pairs[i][0]=pairs[i][1]=-1;
	init_owner(&owner);
	for(unsigned i=0;i<DHCP_TEST_CLIENTS;i++){
		dhcp_client*c=&clients[i];
		if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pairs[i])<0){
			printf("FAIL: DHCP test socketpair: %s\n",strerror(errno));
			goto fail;
		}
		memset(c,0,sizeof(*c));
		c->owner=&owner;
		c->socket=pairs[i][0];
		c->arp_socket=-1;
		c->hardware_len=6;
		c->started=true;
		snprintf(c->link,sizeof(c->link),"test%u",i);
		strlcpy(c->state,"bound",sizeof(c->state));
		if(dhcp_client_worker_start(&owner,c)){
			printf("FAIL: DHCP worker start %u: %s\n",i,strerror(errno));
			goto fail;
		}
		started++;
	}
	for(unsigned attempt=0;attempt<64&&adopted<DHCP_TEST_CLIENTS;attempt++){
		adopted=0;
		if(coro_yield()<0)goto fail;
		for(unsigned i=0;i<DHCP_TEST_CLIENTS;i++)if(clients[i].packet)adopted++;
	}
	test_check(r,adopted==DHCP_TEST_CLIENTS,
		"concurrent DHCP workers all acquire packet ownership");
	for(unsigned i=0;i<DHCP_TEST_CLIENTS;i++)
		if(send(pairs[i][1],"x",1,MSG_NOSIGNAL)!=1)goto fail;
	if(coro_yield()<0)goto fail;
	close(pairs[0][1]);
	pairs[0][1]=-1;
	if(coro_yield()<0)goto fail;
	for(unsigned i=0;i<DHCP_TEST_CLIENTS;i++){
		int slot=(i*17)%DHCP_TEST_CLIENTS;
		dhcp_client*c=&clients[slot];
		if(dhcp_client_worker_stop(&owner,c,false))goto fail;
		started--;
		if(c->packet||c->socket!=-1||c->worker||c->started)goto fail;
		if(pairs[slot][1]>=0)close(pairs[slot][1]);
		pairs[slot][0]=pairs[slot][1]=-1;
	}
	return dhcp_client_workers_close(&owner)?-1:0;
fail:
	for(unsigned i=0;i<DHCP_TEST_CLIENTS;i++){
		dhcp_client*c=&clients[i];
		if(i<started||c->worker)(void)dhcp_client_worker_stop(&owner,c,false);
		close_pair(pairs[i]);
	}
	(void)dhcp_client_workers_close(&owner);
	return -1;
}

int test_dhcp_worker(void){
	struct test_result r={0};
	coro_config config={.max_tasks=DHCP_TEST_CLIENTS+8,
		.max_stack_bytes=(DHCP_TEST_CLIENTS+8)*CORO_STACK_DEFAULT,
		.stack_size=CORO_STACK_DEFAULT};
	int result=coro_run(&config,worker_root,&r);
	test_check(&r,result==0,
		"DHCP workers stay fair while clients disconnect in flight");
	test_check(&r,bus_cancels(),
		"cancelled DHCP bus loop returns and releases its event descriptor");
	test_check(&r,renew_wakes_worker(),
		"renewal wakes the DHCP worker before its next lease deadline");
	test_check(&r,reaps_worker_scope(),
		"cancelled and timed out DHCP workers release their scope");
	test_check(&r,renew_before_wait(),
		"renew before a worker waits rechecks the client state");
	printf("nettools DHCP worker test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}
