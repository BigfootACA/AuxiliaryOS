/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Links made in software, on IPCBUS at /kernel/network: a dummy, a veth
 * pair that ARP crosses from one end to the other, vlans tagged on its ends,
 * a bridge between two of them and one looped onto itself, a bond that
 * fails over from one port to the next, taking them apart, and nobody but
 * root making them.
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
#include<net/if_arp.h>
#include<netinet/in.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<sys/prctl.h>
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

// a new owner of resources on bus, its token in owner: 0 or -errno
static int link_acquire_owner(int bus,const char*label,char*owner,size_t size){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result res={0};
	const char*id;
	int r;

	ipcbus_value_set(args,"label",ipcbus_value_string(label));
	r=ipcbus_call_method(bus,NETWORK,"AcquireOwner",args,&res);
	ipcbus_value_free(args);
	if(r<0)return -errno;
	r=res.status;
	if(!r){
		id=ipcbus_view_string(ipcbus_view_get(res.value,"owner"),NULL);
		if(!id||strlen(id)>=size)r=-EINVAL;
		else snprintf(owner,size,"%s",id);
	}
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

// the link up, as ip link set up does
static bool link_up(const char*name){
	struct ifreq flags;
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	bool ok;
	if(fd<0)return false;
	memset(&flags,0,sizeof(flags));
	snprintf(flags.ifr_name,sizeof(flags.ifr_name),"%s",name);
	ok=!ioctl(fd,SIOCGIFFLAGS,&flags);
	flags.ifr_flags|=IFF_UP;
	ok=ok&&!ioctl(fd,SIOCSIFFLAGS,&flags);
	close(fd);
	return ok;
}

// the link down, as ip link set down does
static bool link_down(const char*name){
	struct ifreq flags;
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	bool ok;
	if(fd<0)return false;
	memset(&flags,0,sizeof(flags));
	snprintf(flags.ifr_name,sizeof(flags.ifr_name),"%s",name);
	ok=!ioctl(fd,SIOCGIFFLAGS,&flags);
	flags.ifr_flags&=~IFF_UP;
	ok=ok&&!ioctl(fd,SIOCSIFFLAGS,&flags);
	close(fd);
	return ok;
}

// whether LinkList says value for key of name
static bool link_says(int bus,const char*name,const char*key,const char*value){
	ipcbus_result res={0};
	bool found=false;
	if(ipcbus_call_method(bus,NETWORK,"LinkList",NULL,&res)<0)return false;
	for(size_t i=0,n=ipcbus_view_count(res.value);i<n;i++){
		ipcbus_view l=ipcbus_view_at(res.value,i);
		const char*s=ipcbus_view_string(ipcbus_view_get(l,"name"),NULL);
		const char*v=ipcbus_view_string(ipcbus_view_get(l,key),NULL);
		if(s&&!strcmp(s,name)&&v&&!strcmp(v,value))found=true;
	}
	ipcbus_result_release(bus,&res);
	return found;
}

// an IPv4 address in a /24 and the link up, as ip addr add and ip link set up do
static bool set_up(const char*name,const char*address){
	struct aux_ifaddrreq req;
	struct sockaddr_in in={.sin_family=AF_INET};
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
	ok=!ioctl(fd,AUX_SIOCAIFADDR,&req);
	close(fd);
	return ok&&link_up(name);
}

// its transmit queue set to length: 0, or the errno
static int set_qlen(const char*name,int length){
	struct ifreq req;
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0),r=0;
	if(fd<0)return errno;
	memset(&req,0,sizeof(req));
	snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",name);
	req.ifr_qlen=length;
	if(ioctl(fd,SIOCSIFTXQLEN,&req))r=errno;
	close(fd);
	return r;
}

// its MTU set unless 0, and its MAC unless NULL; false when either is refused
static bool set_link(const char*name,int mtu,const uint8_t*mac){
	struct ifreq req;
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	bool ok=fd>=0;
	memset(&req,0,sizeof(req));
	snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",name);
	if(ok&&mtu){
		req.ifr_mtu=mtu;
		ok=!ioctl(fd,SIOCSIFMTU,&req);
	}
	if(ok&&mac){
		req.ifr_hwaddr.sa_family=ARPHRD_ETHER;
		memcpy(req.ifr_hwaddr.sa_data,mac,6);
		ok=!ioctl(fd,SIOCSIFHWADDR,&req);
	}
	if(fd>=0)close(fd);
	return ok;
}

static int mtu_of(const char*name){
	struct ifreq req;
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0),mtu=-1;
	if(fd<0)return -1;
	memset(&req,0,sizeof(req));
	snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",name);
	if(!ioctl(fd,SIOCGIFMTU,&req))mtu=req.ifr_mtu;
	close(fd);
	return mtu;
}

// its MAC as the kernel writes one, xx:xx:xx:xx:xx:xx
static bool mac_of(const char*name,char out[18]){
	struct ifreq req;
	const uint8_t*a=(const uint8_t*)req.ifr_hwaddr.sa_data;
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	bool ok;
	if(fd<0)return false;
	memset(&req,0,sizeof(req));
	snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",name);
	ok=!ioctl(fd,SIOCGIFHWADDR,&req);
	close(fd);
	if(ok)snprintf(out,18,"%02x:%02x:%02x:%02x:%02x:%02x",a[0],a[1],a[2],a[3],a[4],a[5]);
	return ok;
}

// a port made of name, or, master NULL, one no more: 0 or -errno
static int link_master(int bus,const char*name,const char*master){
	return master?link_call(bus,"LinkMaster","name",name,"master",master,NULL):link_call(bus,"LinkMaster","name",name,NULL);
}

// whether bridge lists port among its ports
static bool has_port(int bus,const char*bridge,const char*port){
	ipcbus_result res={0};
	bool found=false;
	if(ipcbus_call_method(bus,NETWORK,"LinkList",NULL,&res)<0)return false;
	for(size_t i=0,n=ipcbus_view_count(res.value);i<n;i++){
		ipcbus_view l=ipcbus_view_at(res.value,i),ports;
		const char*s=ipcbus_view_string(ipcbus_view_get(l,"name"),NULL);
		if(!s||strcmp(s,bridge))continue;
		ports=ipcbus_view_get(l,"ports");
		for(size_t k=0,m=ipcbus_view_count(ports);k<m;k++){
			const char*p=ipcbus_view_string(ipcbus_view_at(ports,k),NULL);
			if(p&&!strcmp(p,port))found=true;
		}
	}
	ipcbus_result_release(bus,&res);
	return found;
}

// whether bridge has heard the address of station on port
static bool heard(int bus,const char*bridge,const char*station,const char*port){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result res={0};
	char mac[18];
	bool found=false;
	int r;
	if(!mac_of(station,mac)){
		ipcbus_value_free(args);
		return false;
	}
	ipcbus_value_set(args,"name",ipcbus_value_string(bridge));
	r=ipcbus_call_method(bus,NETWORK,"LinkFdb",args,&res);
	ipcbus_value_free(args);
	if(r<0)return false;
	for(size_t i=0,n=ipcbus_view_count(res.value);i<n;i++){
		ipcbus_view e=ipcbus_view_at(res.value,i);
		const char*a=ipcbus_view_string(ipcbus_view_get(e,"address"),NULL);
		const char*p=ipcbus_view_string(ipcbus_view_get(e,"port"),NULL);
		if(a&&p&&!strcmp(a,mac)&&!strcmp(p,port))found=true;
	}
	ipcbus_result_release(bus,&res);
	return found;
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
	int r;
	if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)||setuid(1003))return 1;
	if((bus=ipcbus_create())<0)return 2;
	r=link_call(bus,"LinkCreate","kind","dummy","name","dummy9",NULL);
	if(r!=-EACCES)return 3;
	r=link_call(bus,"AcquireOwner","label","stranger",NULL);
	if(r!=-EACCES)return 4;
	r=link_call(bus,"ReleaseOwner","owner","forged",NULL);
	return r==-EACCES?0:5;
}

static bool veth(int bus,const char*name,const char*peer){
	return !link_call(bus,"LinkCreate","kind","veth","name",name,"peer",peer,NULL);
}

/*
 * ktb0 and ktc0 each a station at the end of a veth whose other end is a
 * port of ktbr0; and a loop, a veth with both ends ports of one bridge.
 */
static void test_bridge(int bus){
	static char*arping[]={"/bin/arping","-c","2","-w","3","-I","ktb0","10.98.0.2",NULL};
	static char*arping_once[]={"/bin/arping","-c","1","-w","1","-I","ktb0","10.98.0.2",NULL};
	static char*arping_loop[]={"/bin/arping","-c","1","-w","1","-I","ktlbr0","10.97.0.9",NULL};
	check(veth(bus,"ktb0","ktb1")&&veth(bus,"ktc0","ktc1")&&
		!link_call(bus,"LinkCreate","kind","bridge","name","ktbr0",NULL),"a bridge is made");
	check(!link_master(bus,"ktb1","ktbr0")&&!link_master(bus,"ktc1","ktbr0")&&
		has_port(bus,"ktbr0","ktb1")&&has_port(bus,"ktbr0","ktc1"),"and given ports");
	check(link_master(bus,"ktb1","ktbr0")==-EBUSY,"a port is one bridge's at a time");
	check(link_master(bus,"ktbr0","ktbr0")==-ELOOP,"a bridge is no port");
	check(!link_vlan(bus,"ktbr0.7","ktbr0",7)&&
		link_master(bus,"ktbr0.7","ktbr0")==-ELOOP&&!link_call(bus,"LinkDelete","name","ktbr0.7",NULL),
		"nor a vlan on the bridge, which would hand back to it what it sends");
	check(set_qlen("ktb1",1000)==EOPNOTSUPP&&!set_qlen("ktb1",0),"a link keeps no queue, which a loop of them would refill for ever");
	check(link_call(bus,"LinkCreate","kind","dummy","name","ktd%d",NULL)==-EINVAL,"a link's name is no pattern");
	check(link_master(bus,"ktb1","ktc0")==-EINVAL,"nor is a veth a master");
	check(set_up("ktb0","10.98.0.1")&&set_up("ktc0","10.98.0.2")&&
		link_up("ktb1")&&link_up("ktc1")&&link_up("ktbr0"),"all of them up");
	check(!run(arping),"ARP crosses the bridge from one port to the other");
	check(heard(bus,"ktbr0","ktb0","ktb1")&&heard(bus,"ktbr0","ktc0","ktc1"),"which heard each station where it is");
	check(!link_master(bus,"ktc1",NULL)&&!has_port(bus,"ktbr0","ktc1")&&run(arping_once),
		"a port taken off passes nothing on");
	check(!heard(bus,"ktbr0","ktc0","ktc1"),"and what was heard there is forgotten");
	check(!link_master(bus,"ktc1","ktbr0")&&!link_call(bus,"LinkDelete","name","ktc0",NULL)&&
		!has_port(bus,"ktbr0","ktc1")&&has_port(bus,"ktbr0","ktb1"),"a port taken apart is off its bridge");
	check(!link_call(bus,"LinkDelete","name","ktbr0",NULL)&&link_master(bus,"ktb1",NULL)==-ENOENT,
		"taking the bridge apart lets its ports go");
	check(!link_call(bus,"LinkDelete","name","ktb0",NULL),"and its stations go");
	check(veth(bus,"ktl0","ktl1")&&!link_call(bus,"LinkCreate","kind","bridge","name","ktlbr0",NULL)&&
		!link_master(bus,"ktl0","ktlbr0")&&!link_master(bus,"ktl1","ktlbr0")&&
		link_up("ktl0")&&link_up("ktl1")&&set_up("ktlbr0","10.97.0.1"),"a bridge looped onto itself");
	run(arping_loop);
	check(!link_call(bus,"LinkDelete","name","ktlbr0",NULL)&&!link_call(bus,"LinkDelete","name","ktl0",NULL),
		"floods round it and is still there to take apart");
}

/*
 * ktbond0 on ktd0 and kte0, veths whose other ends are ports of ktbr1, a
 * bridge with an address to ask after; ktd0 goes down, and kte0 takes over.
 */
static void test_bond(int bus){
	static char*arping[]={"/bin/arping","-c","2","-w","3","-I","ktbond0","10.96.0.2",NULL};
	check(link_call(bus,"LinkCreate","kind","bond","name","ktbond9","mode","bogus",NULL)==-EINVAL,
		"a bond of no mode there is is not made");
	check(!link_call(bus,"LinkCreate","kind","bond","name","ktbond1","mode","round-robin",NULL)&&
		link_says(bus,"ktbond1","mode","round-robin")&&!link_call(bus,"LinkDelete","name","ktbond1",NULL),
		"a round-robin bond is made");
	check(veth(bus,"ktd0","ktd1")&&veth(bus,"kte0","kte1")&&
		!link_call(bus,"LinkCreate","kind","bond","name","ktbond0",NULL)&&
		!link_call(bus,"LinkCreate","kind","bridge","name","ktbr1",NULL)&&
		link_says(bus,"ktbond0","mode","active-backup"),"an active-backup bond is made, by default");
	check(!link_master(bus,"ktd0","ktbond0")&&!link_master(bus,"kte0","ktbond0")&&
		!link_master(bus,"ktd1","ktbr1")&&!link_master(bus,"kte1","ktbr1")&&
		has_port(bus,"ktbond0","ktd0")&&has_port(bus,"ktbond0","kte0"),"and given ports");
	check(link_master(bus,"ktbond0","ktbr1")==-ELOOP,"a bond is no port");
	check(link_up("ktd0")&&link_up("ktd1")&&link_up("kte0")&&link_up("kte1")&&
		set_up("ktbr1","10.96.0.2")&&set_up("ktbond0","10.96.0.1"),"all of them up");
	check(!run(arping)&&link_says(bus,"ktbond0","active","ktd0"),"ARP goes out on the first port, and is answered");
	check(link_down("ktd0")&&!run(arping)&&link_says(bus,"ktbond0","active","kte0"),
		"that one down, the next takes over");
	check(link_up("ktd0")&&link_says(bus,"ktbond0","active","kte0"),"and keeps it while it stays up");
	check(!link_call(bus,"LinkDelete","name","ktbond0",NULL)&&link_master(bus,"ktd0",NULL)==-ENOENT&&
		!link_call(bus,"LinkDelete","name","ktbr1",NULL)&&
		!link_call(bus,"LinkDelete","name","ktd0",NULL)&&!link_call(bus,"LinkDelete","name","kte0",NULL),
		"taken apart, its ports let go");
}

bool kernel_sockets_denied(int bus){
	ipcbus_result res={0};
	int rc=ipcbus_call_method(bus,NETWORK,"Sockets",NULL,&res);
	bool denied=(rc<0?errno:-res.status)==EACCES;
	ipcbus_result_release(bus,&res);
	return denied;
}

void test_link_abi(void){
	static char*arping[]={"/bin/arping","-c","2","-w","3","-I","ktv0","10.99.0.2",NULL};
	static char*arping_vlan[]={"/bin/arping","-c","2","-w","3","-I","ktv0.10","10.99.10.2",NULL};
	char owner[32]={0};
	int bus=ipcbus_create(),status=0;
	int other=ipcbus_create();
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
	{
		char mac[18];
		static const uint8_t moved[6]={0x02,0x00,0x00,0x00,0x55,0x01};
		check(set_link("ktv1",0,moved)&&mac_of("ktv1.10",mac)&&!strcmp(mac,"02:00:00:00:55:01"),
			"a vlan follows the address the interface below takes");
		check(set_link("ktv1",1400,NULL)&&mtu_of("ktv1.10")==1396,"and comes down with its MTU, by the tag");
		check(!run(arping_vlan),"and still answers across");
	}
	check(!link_call(bus,"LinkDelete","name","ktv0.10",NULL)&&!if_nametoindex("ktv0.10")&&if_nametoindex("ktv1.10"),
		"a vlan goes on its own");
	check(!link_call(bus,"LinkDelete","name","ktv0",NULL)&&!if_nametoindex("ktv0")&&!if_nametoindex("ktv1"),
		"taking one end apart takes both");
	check(!if_nametoindex("ktv1.10")&&!listed(bus,"ktv1.10","vlan",NULL),"and the vlans on them");
	// two tags, as 802.1ad has them, and no more: a frame of a tag for each would be taken that deep
	check(!link_vlan(bus,"ktq1","ktdummy0",100)&&!link_vlan(bus,"ktq2","ktq1",200),"a vlan on a vlan is made");
	check(link_vlan(bus,"ktq3","ktq2",300)==-ELOOP&&!if_nametoindex("ktq3"),"but not a third on that");
	check(!link_call(bus,"LinkDelete","name","ktq1",NULL)&&!if_nametoindex("ktq2"),"the one below taking the one on it");
	check(!link_call(bus,"LinkDelete","name","ktdummy0",NULL)&&!if_nametoindex("ktdummy0"),"and the dummy goes");
	check(link_call(bus,"LinkDelete","name","lo",NULL)==-ENOENT,"what was not made so is not taken apart");
	test_bridge(bus);
	test_bond(bus);
	check(!link_acquire_owner(bus,"ktest",owner,sizeof(owner))&&owner[0],
		"root acquires an owner token");
	check(link_call(bus,"ReleaseOwner","owner","forged",NULL)==-EACCES,
		"a token that was not issued is refused");
	check(other>=0&&link_call(other,"ReleaseOwner","owner",owner,NULL)==-EACCES,
		"an owner token belongs to the bus that obtained it");
	check(!link_call(bus,"ReleaseOwner","owner",owner,NULL),"its owner releases it");
	if(other>=0)ipcbus_destroy(other);
	pid=fork();
	if(!pid)_exit(as_stranger());
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&
		!WEXITSTATUS(status),
		"nobody but root changes links or owns their resources");
	ipcbus_destroy(bus);
}
