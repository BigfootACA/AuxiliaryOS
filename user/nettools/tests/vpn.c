// SPDX-License-Identifier: LGPL-3.0-or-later
#include<net/if.h>
#include<poll.h>
#include<signal.h>
#include<stdlib.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<unistd.h>
#include<ipcbus.h>
#include"../netd/netd.h"
#include"tests.h"

#define WG_PATH "/kernel/network/wireguard"

static int request(int bus,const char*path,const char*method,const char*name,
	int key,bool start,const char*endpoint,int port,ipcbus_result*reply){
	static const uint8_t peer[32]={
		0xde,0x9e,0xdb,0x7d,0x7b,0x7d,0xc1,0xb4,0xd3,0x5b,0x61,0xc2,0xec,0xe4,0x35,0x37,
		0x3f,0x83,0x43,0xc8,0x5b,0x78,0x67,0x4d,0xad,0xfc,0x7e,0x14,0x6f,0x88,0x2b,0x4f,
	};
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,name);
	if(start){
		ipcbus_write_key(&w,"underlay");ipcbus_write_string(&w,"lo");
		ipcbus_write_key(&w,"address");ipcbus_write_string(&w,"198.18.7.1");
		ipcbus_write_key(&w,"allowed_ip");ipcbus_write_string(&w,"198.18.7.2");
		ipcbus_write_key(&w,"endpoint");ipcbus_write_string(&w,endpoint);
		ipcbus_write_key(&w,"endpoint_port");ipcbus_write_int(&w,51902);
		ipcbus_write_key(&w,"listen_port");ipcbus_write_int(&w,port);
		ipcbus_write_key(&w,"peer_key");ipcbus_write_blob(&w,peer,sizeof(peer));
		if(key>=0){ipcbus_write_key(&w,"private_key");ipcbus_write_fd(&w,key);}
	}
	ipcbus_write_map_end(&w);
	r=ipcbus_call_method_writer(bus,path,method,&w,reply)<0?errno:-reply->status;
	ipcbus_writer_fini(&w);
	if(r&&r!=EINVAL&&r!=EEXIST&&r!=EACCES)
		printf("VPN %s %s: %s (%d)\n",path,method,strerror(r),r);
	return r;
}

static void serve_netd(int ready){
	netd*n=calloc(1,sizeof(*n));
	if(!n||(n->bus=ipcbus_create())<0||netd_config_default(&n->config)||netd_bus_init(n))_exit(1);
	if(write(ready,"1",1)!=1)_exit(1);
	close(ready);
	while(ipcbus_poll(n->bus,-1)>=0);
	_exit(1);
}

static bool cli_start(void){
	static const char private_key[]="dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=\n";
	static const char peer_key[]="3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08=";
	int p[2],status;
	pid_t child;
	if(pipe(p)<0)return false;
	if(write(p[1],private_key,sizeof(private_key)-1)!=sizeof(private_key)-1){
		close(p[0]);close(p[1]);return false;
	}
	close(p[1]);
	child=fork();
	if(!child){
		char fd[16];
		snprintf(fd,sizeof(fd),"%d",p[0]);
		char*const argv[]={"nettools","netctl","vpn","start","wgnetd","lo",
			"198.18.7.1","198.18.7.2","127.0.0.1","51902","51903",(char*)peer_key,"--key-fd",fd,NULL};
		execv("/bin/nettools",argv);
		_exit(127);
	}
	close(p[0]);
	if(child<0)return false;
	while(waitpid(child,&status,0)<0)if(errno!=EINTR)return false;
	return WIFEXITED(status)&&WEXITSTATUS(status)==0;
}

static __attribute__((noinline)) void test_netd_vpn(struct test_result*t,int key){
	ipcbus_result reply={.timeout_ms=3000};
	int pipefd[2],bus=-1,r;
	pid_t child;
	char ack;
	if(pipe(pipefd)<0){test_check(t,false,"VPN netd: create ready pipe");return;}
	child=fork();
	if(!child){close(pipefd[0]);serve_netd(pipefd[1]);}
	close(pipefd[1]);
	struct pollfd p={.fd=pipefd[0],.events=POLLIN};
	bool ready=child>0&&poll(&p,1,3000)==1&&read(pipefd[0],&ack,1)==1;
	close(pipefd[0]);
	test_check(t,ready,"VPN netd: register manager methods");
	if(!ready||(bus=ipcbus_create())<0)goto out;
	r=request(bus,NETD_BUS_PATH,"StartVpn","wgnetd",key,true,"127.0.0.1",51903,&reply);
	test_check(t,!r&&if_nametoindex("wgnetd"),"VPN netd: manager starts the tunnel with a key FD");
	ipcbus_result_release(bus,&reply);
	if(r)goto out;
	r=request(bus,NETD_BUS_PATH,"VpnStatus","wgnetd",-1,false,NULL,0,&reply);
	test_check(t,!r&&ipcbus_view_get(reply.value,"up").at&&
		!ipcbus_view_get(reply.value,"private_key").at,"VPN netd: status only returns public state");
	ipcbus_result_release(bus,&reply);
	r=request(bus,NETD_BUS_PATH,"StopVpn","wgnetd",-1,false,NULL,0,&reply);
	test_check(t,!r&&!if_nametoindex("wgnetd"),"VPN netd: manager stops the tunnel");
	ipcbus_result_release(bus,&reply);
	test_check(t,cli_start()&&if_nametoindex("wgnetd"),"VPN netd: netctl restarts using a base64 key on an FD");
out:
	if(bus>=0)ipcbus_destroy(bus);
	if(child>0){
		kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
		for(unsigned i=0;i<100&&if_nametoindex("wgnetd");i++)usleep(10000);
		test_check(t,!if_nametoindex("wgnetd"),"VPN netd: daemon exit revokes tunnel ownership");
	}
}

int test_vpn(void){
	static const uint8_t private_key[32]={
		0x77,0x07,0x6d,0x0a,0x73,0x18,0xa5,0x7d,0x3c,0x16,0xc1,0x72,0x51,0xb2,0x66,0x45,
		0xdf,0x4c,0x2f,0x87,0xeb,0xc0,0x99,0x2a,0xb1,0x77,0xfb,0xa5,0x1d,0xb9,0x2c,0x2a,
	};
	struct test_result t={0};
	ipcbus_result reply={0};
	int owner=ipcbus_create(),other=ipcbus_create();
	int key=memfd_create("vpn-test-key",MFD_CLOEXEC);
	int r;
	test_check(&t,owner>=0&&other>=0&&key>=0,"VPN: allocate control buses and key FD");
	if(owner<0||other<0||key<0)goto out;
	r=write(key,private_key,sizeof(private_key));
	test_check(&t,r==sizeof(private_key),"VPN: write the test key");
	if(r!=sizeof(private_key))goto out;
	r=request(owner,WG_PATH,"Start","wgtest",-1,true,"127.0.0.1",51901,&reply);
	test_check(&t,r==EINVAL&&!if_nametoindex("wgtest"),"VPN: missing key leaves no link");
	ipcbus_result_release(owner,&reply);
	r=request(owner,WG_PATH,"Start","wgtest",key,true,"224.0.0.1",51901,&reply);
	test_check(&t,r==EINVAL&&!if_nametoindex("wgtest"),"VPN: reject a multicast endpoint");
	ipcbus_result_release(owner,&reply);
	r=request(owner,WG_PATH,"Start","wgtest",key,true,"127.0.0.1",51901,&reply);
	test_check(&t,!r&&if_nametoindex("wgtest"),"VPN: start creates the kernel L3 link");
	ipcbus_result_release(owner,&reply);
	if(r)goto out;
	r=request(owner,WG_PATH,"Start","wgtest",key,true,"127.0.0.1",51901,&reply);
	test_check(&t,r==EEXIST,"VPN: duplicate start preserves the running link");
	ipcbus_result_release(owner,&reply);
	r=request(other,WG_PATH,"Stop","wgtest",-1,false,NULL,0,&reply);
	test_check(&t,r==EACCES&&if_nametoindex("wgtest"),"VPN: foreign bus cannot stop a tunnel");
	ipcbus_result_release(other,&reply);
	r=request(owner,WG_PATH,"Status","wgtest",-1,false,NULL,0,&reply);
	test_check(&t,!r&&!ipcbus_view_get(reply.value,"private_key").at,
		"VPN: status never exposes private keys");
	ipcbus_result_release(owner,&reply);
	test_vpn_wire(&t);
	r=request(owner,WG_PATH,"Stop","wgtest",-1,false,NULL,0,&reply);
	test_check(&t,!r&&!if_nametoindex("wgtest"),"VPN: stop removes the link");
	ipcbus_result_release(owner,&reply);
	r=request(owner,WG_PATH,"Start","wgtest",key,true,"127.0.0.1",51901,&reply);
	test_check(&t,!r,"VPN: stop releases the UDP port and address");
	ipcbus_result_release(owner,&reply);
	ipcbus_destroy(owner);owner=-1;
	for(unsigned i=0;i<100&&if_nametoindex("wgtest");i++)usleep(10000);
	test_check(&t,!if_nametoindex("wgtest"),"VPN: owner death removes the link");
out:
	if(other>=0)ipcbus_destroy(other);
	if(owner>=0)ipcbus_destroy(owner);
	if(key>=0){test_netd_vpn(&t,key);close(key);}
	return (int)t.failed;
}
