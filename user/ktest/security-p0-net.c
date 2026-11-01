/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<netinet/in.h>
#include<netinet/ip_icmp.h>
#include<netinet/icmp6.h>
#include<stdbool.h>
#include<sys/socket.h>
#include<sys/wait.h>
#include<unistd.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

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
