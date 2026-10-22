/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Links made in software, on IPCBUS at /kernel/network: a dummy, a veth
 * pair that ARP crosses from one end to the other, vlans tagged on its ends,
 * taking them apart, and nobody but root making them.
 */
#include<errno.h>
#include<fcntl.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<arpa/inet.h>
#include<net/if.h>
#include<netinet/in.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<sys/wait.h>
#include<ipcbus.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define NETWORK "/kernel/network"

// a method of /kernel/network with string arguments, key and value in turn, NULL ended: its status, or -errno
static int link_call(int bus,const char*method,...){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result res={0};
	const char*key;
	va_list ap;
	int r;
	va_start(ap,method);
	while((key=va_arg(ap,const char*))){
		const char*value=va_arg(ap,const char*);
		ipcbus_value_set(args,key,ipcbus_value_string(value));
	}
	va_end(ap);
	r=ipcbus_call_method(bus,NETWORK,method,args,&res);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	r=res.status;
	ipcbus_result_release(bus,&res);
	return r;
}

// a vlan of id on parent: 0 or -errno
static int link_vlan(int bus,const char*name,const char*parent,int64_t id){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result res={0};
	int r;
	ipcbus_value_set(args,"kind",ipcbus_value_string("vlan"));
	ipcbus_value_set(args,"name",ipcbus_value_string(name));
	ipcbus_value_set(args,"parent",ipcbus_value_string(parent));
	ipcbus_value_set(args,"id",ipcbus_value_int(id));
	r=ipcbus_call_method(bus,NETWORK,"LinkCreate",args,&res);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	r=res.status;
	ipcbus_result_release(bus,&res);
	return r;
}

static bool listed(int bus,const char*name,const char*kind,const char*peer){
	ipcbus_result res={0};
	bool found=false;
	if(ipcbus_call_method(bus,NETWORK,"LinkList",NULL,&res)<0)return false;
	for(size_t i=0,n=ipcbus_view_count(res.value);i<n&&!found;i++){
		ipcbus_view l=ipcbus_view_at(res.value,i);
		const char*s=ipcbus_view_string(ipcbus_view_get(l,"name"),NULL);
		const char*k=ipcbus_view_string(ipcbus_view_get(l,"kind"),NULL);
		const char*p=ipcbus_view_string(ipcbus_view_get(l,"peer"),NULL);
		found=s&&!strcmp(s,name)&&k&&!strcmp(k,kind)&&(!peer||(p&&!strcmp(p,peer)));
	}
	ipcbus_result_release(bus,&res);
	return found;
}

// an IPv4 address in a /24 and the link up, as ip addr add and ip link set up do
static bool set_up(const char*name,const char*address){
	struct aux_ifaddrreq req;
	struct sockaddr_in in={.sin_family=AF_INET};
	struct ifreq flags;
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	bool ok;
	if(fd<0)return false;
	memset(&req,0,sizeof(req));
	snprintf(req.ifar_name,sizeof(req.ifar_name),"%s",name);
	inet_pton(AF_INET,address,&in.sin_addr);
	memcpy(&req.ifar_addr,&in,sizeof(in));
	in.sin_addr.s_addr|=htonl(0xff);
	memcpy(&req.ifar_broadaddr,&in,sizeof(in));
	inet_pton(AF_INET,"255.255.255.0",&in.sin_addr);
	memcpy(&req.ifar_netmask,&in,sizeof(in));
	memset(&flags,0,sizeof(flags));
	snprintf(flags.ifr_name,sizeof(flags.ifr_name),"%s",name);
	ok=!ioctl(fd,AUX_SIOCAIFADDR,&req)&&!ioctl(fd,SIOCGIFFLAGS,&flags);
	flags.ifr_flags|=IFF_UP;
	ok=ok&&!ioctl(fd,SIOCSIFFLAGS,&flags);
	close(fd);
	return ok;
}

// a program run to its end: its exit status, -1 when it did not exit
static int run(char*const*argv){
	char*envp[]={"PATH=/bin:/sbin",NULL};
	int status=0;
	pid_t pid=fork();
	if(!pid){
		int null=open("/dev/null",O_WRONLY|O_CLOEXEC);
		if(null>=0){
			dup2(null,1);
			dup2(null,2);
		}
		execve(argv[0],argv,envp);
		_exit(127);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static int as_stranger(void){
	int bus;
	if(setuid(1003))return 1;
	if((bus=ipcbus_create())<0)return 2;
	return link_call(bus,"LinkCreate","kind","dummy","name","dummy9",NULL)==-EACCES?0:3;
}

void test_links(void){
	static char*arping[]={"/bin/arping","-c","2","-w","3","-I","ktv0","10.99.0.2",NULL};
	static char*arping_vlan[]={"/bin/arping","-c","2","-w","3","-I","ktv0.10","10.99.10.2",NULL};
	int bus=ipcbus_create(),status=0;
	pid_t pid;
	printf("ktest: links\n");
	if(bus<0){
		check(false,"a bus to make links over");
		return;
	}
	check(!link_call(bus,"LinkCreate","kind","dummy","name","ktdummy0",NULL)&&if_nametoindex("ktdummy0"),"a dummy link is made");
	check(listed(bus,"ktdummy0","dummy",NULL),"and listed");
	check(link_call(bus,"LinkCreate","kind","dummy","name","ktdummy0",NULL)==-EEXIST,"a name there already is not made twice");
	check(link_call(bus,"LinkCreate","kind","bogus","name","ktbogus",NULL)==-EPROTONOSUPPORT,"nor a kind there is not");
	check(!link_call(bus,"LinkCreate","kind","veth","name","ktv0","peer","ktv1",NULL)&&if_nametoindex("ktv0")&&if_nametoindex("ktv1"),
		"a veth pair is made, both ends");
	check(listed(bus,"ktv0","veth","ktv1")&&listed(bus,"ktv1","veth","ktv0"),"each listed with the other");
	check(set_up("ktv0","10.99.0.1")&&set_up("ktv1","10.99.0.2"),"each end given an address and up");
	check(!run(arping),"ARP asked on one end is answered from the other");
	check(!link_vlan(bus,"ktv0.10","ktv0",10)&&!link_vlan(bus,"ktv1.10","ktv1",10),"a vlan made on each end");
	check(listed(bus,"ktv0.10","vlan",NULL),"and listed");
	check(link_vlan(bus,"ktv0.11","ktv0",10)==-EEXIST,"one id is one vlan on an interface");
	check(set_up("ktv0.10","10.99.10.1")&&set_up("ktv1.10","10.99.10.2"),"each given an address and up");
	check(!run(arping_vlan),"ARP crosses tagged, and comes back untagged on the vlan");
	check(!link_call(bus,"LinkDelete","name","ktv0.10",NULL)&&!if_nametoindex("ktv0.10")&&if_nametoindex("ktv1.10"),
		"a vlan goes on its own");
	check(!link_call(bus,"LinkDelete","name","ktv0",NULL)&&!if_nametoindex("ktv0")&&!if_nametoindex("ktv1"),
		"taking one end apart takes both");
	check(!if_nametoindex("ktv1.10")&&!listed(bus,"ktv1.10","vlan",NULL),"and the vlans on them");
	check(!link_call(bus,"LinkDelete","name","ktdummy0",NULL)&&!if_nametoindex("ktdummy0"),"and the dummy goes");
	check(link_call(bus,"LinkDelete","name","lo",NULL)==-ENOENT,"what was not made so is not taken apart");
	pid=fork();
	if(!pid)_exit(as_stranger());
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status),"nobody but root makes links");
	ipcbus_destroy(bus);
}
