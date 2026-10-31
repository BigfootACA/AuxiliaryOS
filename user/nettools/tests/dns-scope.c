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
	return (int)r.failed;
}
