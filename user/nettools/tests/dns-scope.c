/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../dnsd/dnsd.h"
#include"tests.h"

static void link_init(dnsd_link*link,const char*id,const char*domain,
	unsigned priority,unsigned metric,bool default_route){
	memset(link,0,sizeof(*link));
	strlcpy(link->id,id,sizeof(link->id));
	link->nservers=1;
	strlcpy(link->servers[0].text,"192.0.2.1",sizeof(link->servers[0].text));
	link->priority=priority;
	link->metric=metric;
	link->default_route=default_route;
	if(domain){
		strlcpy(link->domains[0],domain,sizeof(link->domains[0]));
		link->ndomains=1;
	}
}

int test_dns_scope(void){
	static dnsd d;
	static uint8_t answer[DNSD_PACKET_MAX];
	uint32_t ttl=0;
	size_t length=0;
	char source[24]="";
	dns_question question;
	struct test_result r={0};
	dnsd_link*a,*b,*c;
	memset(&d,0,sizeof(d));
	d.nlinks=3;
	a=&d.links[0];b=&d.links[1];c=&d.links[2];
	link_init(a,"l1","internal",1,100,false);
	link_init(b,"l2","internal",2,100,false);
	link_init(c,"l3",NULL,0,50,true);
	test_check(&r,dnsd_select_link(&d,"host.internal")==b,
		"choose the highest-priority matching route domain");
	strlcpy(b->domains[1],"sub.internal",sizeof(b->domains[1]));
	b->ndomains=2;
	link_init(a,"l1","internal",9,100,false);
	test_check(&r,dnsd_select_link(&d,"host.sub.internal")==b,
		"prefer the longest matching DNS suffix");
	test_check(&r,dnsd_select_link(&d,"www.example.net")==c,
		"use a DNS-default link when no suffix matches");
	c->default_route=false;
	link_init(a,"l1","internal",1,900,false);
	link_init(b,"l2","other",1,100,false);
	test_check(&r,dnsd_select_link(&d,"www.example.net")==b,
		"rank equal scopes by metric");
	link_init(a,"l1","other",1,100,false);
	test_check(&r,dnsd_select_link(&d,"www.example.net")==a,
		"break equal scopes by stable link id");
	memset(&d,0,sizeof(d));
	d.nlinks=1;
	d.ndots=1;
	d.timeout_ms=100;
	d.attempts=1;
	a=&d.links[0];
	link_init(a,"l1","corp.example",1,100,false);
	a->servers[0].family=AF_INET6;
	a->servers[0].port=53;
	inet_pton(AF_INET6,"2001:db8::53",a->servers[0].address);
	memset(&question,0,sizeof(question));
	question.id=0x1234;
	question.type=DNS_TYPE_A;
	question.class_=DNS_CLASS_IN;
	strlcpy(question.name,"host.corp.example",sizeof(question.name));
	test_check(&r,dnsd_query_packet(&d,&question,NULL,1003,answer,
		sizeof(answer),&length,&ttl,source,sizeof(source))!=0||
		(answer[3]&15U)!=3,
		"forward a route domain instead of answering NXDOMAIN");
	return (int)r.failed;
}
