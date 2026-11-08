#include<errno.h>
#include<net/if.h>
#include<net/route.h>
#include<netinet/in.h>
#include<netinet/ip_icmp.h>
#include<netinet/icmp6.h>
#include<stdbool.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/capability.h>
#include<sys/ioctl.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<unistd.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

static bool probe_admin_ioctl(int family,int credentials){
	int status;
	pid_t child=fork();
	if(child==0){
		struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
		struct __user_cap_data_struct caps[2];
		struct ifreq req={0};
		unsigned long actions[]={
			SIOCSIFNAME,SIOCSIFFLAGS,SIOCSIFMTU,SIOCSIFTXQLEN,
			SIOCSIFHWADDR,SIOCSIFMETRIC,SIOCSIFMAP,SIOCSIFADDR,
			SIOCSIFDSTADDR,SIOCSIFBRDADDR,SIOCSIFNETMASK,SIOCDIFADDR,
			SIOCADDRT,SIOCDELRT,SIOCSARP,SIOCDARP,
			AUX_SIOCAIFADDR,AUX_SIOCDIFADDR,
		};
		int fd=socket(family,SOCK_DGRAM,0);
		if(fd<0)_exit(120);
		if(credentials==1){
			if(capget(&header,caps))_exit(121);
			caps[0].effective&=~(1U<<CAP_NET_ADMIN);
			if(capset(&header,caps))_exit(122);
		}else{
			if(credentials==2&&prctl(PR_SET_KEEPCAPS,1,0,0,0))_exit(123);
			if(setresuid(1000,1000,1000))_exit(123);
			if(credentials==2){
				if(capget(&header,caps))_exit(121);
				caps[0].effective=1U<<CAP_NET_ADMIN;
				if(capset(&header,caps))_exit(122);
			}
		}
		strcpy(req.ifr_name,"lo");
		if(ioctl(fd,SIOCGIFMTU,&req)||req.ifr_mtu<=0)_exit(124);
		if(credentials==2){
			bool good=!ioctl(fd,SIOCSIFMTU,&req);
			close(fd);
			_exit(good?0:125);
		}
		if(ioctl(fd,SIOCSIFMTU,&req)!=-1||errno!=EPERM)_exit(125);
		for(size_t i=0;i<sizeof(actions)/sizeof(*actions);i++){
			if(family==AF_INET6&&(i>=8&&i!=11&&i!=12&&i!=13))continue;
			if(ioctl(fd,actions[i],NULL)!=-1||errno!=EPERM)_exit(126);
		}
		close(fd);
		_exit(0);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool probe_raw(int family){
	int status,fd;
	pid_t child=fork();
	if(child==0){
		if(setresuid(1000,1000,1000))_exit(120);
		fd=socket(family,SOCK_RAW,1);
		if(fd<0&&errno==EPERM)_exit(0);
		if(fd>=0)close(fd);
		_exit(121);
	}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))return false;
	return true;
}

static bool probe_ping(int family,int protocol){
	int status,fd;
	pid_t child=fork();
	if(child==0){
		if(setresuid(1000,1000,1000))_exit(120);
		fd=socket(family,SOCK_DGRAM,protocol);
		if(fd<0&&errno==EPERM)_exit(0);
		if(fd>=0)close(fd);
		_exit(121);
	}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))
		return false;
	return true;
}

static bool probe_bind(int family,int port,int expected){
	int status,fd;
	pid_t child=fork();
	if(child==0){
		if(setresuid(1000,1000,1000))_exit(120);
		fd=socket(family,SOCK_STREAM,0);
		if(fd<0)_exit(122);
		int r;
		if(family==AF_INET6){
			struct sockaddr_in6 address={
				.sin6_family=family,.sin6_port=htons(port)
			};
			r=bind(fd,(struct sockaddr*)&address,sizeof(address));
		}else{
			struct sockaddr_in address={
				.sin_family=family,.sin_port=htons(port)
			};
			r=bind(fd,(struct sockaddr*)&address,sizeof(address));
		}
		if(r<0&&errno==expected)_exit(0);
		if(r>=0)close(fd);
		_exit(123);
	}
	if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))return false;
	return true;
}

void test_security_p0_net(void){
	check(probe_admin_ioctl(AF_INET,false),
		"IPv4 network changes require CAP_NET_ADMIN; reads remain available");
	check(probe_admin_ioctl(AF_INET,true),
		"root without CAP_NET_ADMIN cannot change network configuration");
	check(probe_admin_ioctl(AF_INET6,false),
		"IPv6 network changes require CAP_NET_ADMIN");
	check(probe_admin_ioctl(AF_INET,2),
		"a non-root process with CAP_NET_ADMIN can configure an interface");
	check(probe_raw(AF_INET),"IPv4 raw sockets require CAP_NET_RAW");
	check(probe_raw(AF_INET6),"IPv6 raw sockets require CAP_NET_RAW");
	check(probe_ping(AF_INET,IPPROTO_ICMP),
		"IPv4 ICMP datagrams require CAP_NET_RAW");
	check(probe_ping(AF_INET6,IPPROTO_ICMPV6),
		"IPv6 ICMPv6 datagrams require CAP_NET_RAW");
	check(probe_bind(AF_INET,22,EACCES),
		"IPv4 privileged ports require CAP_NET_BIND_SERVICE");
	check(probe_bind(AF_INET6,22,EACCES),
		"IPv6 privileged ports require CAP_NET_BIND_SERVICE");
}
