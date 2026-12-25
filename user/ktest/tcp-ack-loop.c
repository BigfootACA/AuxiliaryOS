/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Two ends that both hold data back do not answer each other's acknowledgements forever. */
#include<errno.h>
#include<poll.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<netinet/in.h>
#include<netinet/tcp.h>
#include<sys/socket.h>

extern void ktest_check(bool ok,const char*what);

// longer than an acknowledgement is put off
#define DELAYED_US 150000
#define WAIT_MS 5000
// what a handful of segments and their acknowledgements stay far below
#define SEGMENTS_MAX 40

static bool pair_open(int family,int*first,int*second){
	struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
	struct sockaddr_in6 in6={.sin6_family=AF_INET6,.sin6_addr=IN6ADDR_LOOPBACK_INIT};
	struct sockaddr*address=family==AF_INET?(struct sockaddr*)&in:(struct sockaddr*)&in6;
	socklen_t size=family==AF_INET?sizeof(in):sizeof(in6);
	int listener=socket(family,SOCK_STREAM,0);
	bool good=listener>=0&&!bind(listener,address,size)&&!listen(listener,1)&&!getsockname(listener,address,&size)&&
		(*first=socket(family,SOCK_STREAM,0))>=0&&!connect(*first,address,size)&&(*second=accept(listener,NULL,NULL))>=0;
	if(listener>=0)close(listener);
	return good;
}

static bool option_set(int fd,int option,int value){
	return !setsockopt(fd,IPPROTO_TCP,option,&value,sizeof(value));
}

static bool option_quiet(int fd){
	struct tcp_info info={0};
	socklen_t size=sizeof(info);
	return !getsockopt(fd,IPPROTO_TCP,TCP_INFO,&info,&size)&&info.tcpi_segs_out<SEGMENTS_MAX;
}

// whether just this comes, and then the end if so asked
static bool receives(int fd,const char*want,bool end){
	char data[16];
	size_t size=strlen(want),done=0;
	struct pollfd item={.fd=fd,.events=POLLIN};
	while(done<size){
		ssize_t r=poll(&item,1,WAIT_MS)==1?recv(fd,data+done,sizeof(data)-done,MSG_DONTWAIT):-1;
		if(r<=0)return false;
		done+=(size_t)r;
	}
	if(done!=size||memcmp(data,want,size))return false;
	return !end||(poll(&item,1,WAIT_MS)==1&&!recv(fd,data,sizeof(data),MSG_DONTWAIT));
}

static void ack_loop(int family,bool quick,bool cork,bool finish){
	int first=-1,second=-1,more=cork?0:MSG_MORE;
	const char*name=family==AF_INET?"IPv4":"IPv6",*ack=quick?"immediate":"delayed",*hold=cork?"TCP_CORK":"MSG_MORE";
	char what[128];
	bool good=pair_open(family,&first,&second)&&option_set(first,TCP_QUICKACK,0)&&send(second,"x",1,0)==1;
	if(cork)good=good&&option_set(first,TCP_CORK,1)&&option_set(second,TCP_CORK,1);
	// neither is to be sent yet, while the one acknowledges what it got
	good=good&&send(first,"a",1,more)==1&&send(second,"b",1,more)==1;
	if(quick)good=good&&option_set(first,TCP_QUICKACK,1);
	usleep(DELAYED_US);
	snprintf(what,sizeof(what),"%s ends that hold data back with %s get by with a few segments after an %s acknowledgement",name,hold,ack);
	ktest_check(good&&option_quiet(first)&&option_quiet(second),what);
	if(finish)good=good&&!shutdown(first,SHUT_WR)&&!shutdown(second,SHUT_WR);
	else if(cork)good=good&&option_set(first,TCP_CORK,0)&&option_set(second,TCP_CORK,0);
	else good=good&&send(first,"c",1,0)==1&&send(second,"d",1,0)==1;
	snprintf(what,sizeof(what),"%s data held back with %s comes in order%s",name,hold,finish?" and before the end":"");
	ktest_check(good&&receives(second,finish||cork?"a":"ac",finish)&&receives(first,finish||cork?"xb":"xbd",finish),what);
	if(first>=0)close(first);
	if(second>=0)close(second);
}

void test_tcp_ack_loop(void){
	static const int families[]={AF_INET,AF_INET6};
	for(unsigned i=0;i<2;i++)for(unsigned how=0;how<8;how++)
		ack_loop(families[i],!(how&1),how&2,how&4);
}
