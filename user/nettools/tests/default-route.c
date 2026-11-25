// SPDX-License-Identifier: LGPL-3.0-or-later
#include<stdlib.h>
#include"../netd/netd.h"
#include"tests.h"

static void uplink(netd*n,size_t i,const char*id,const char*type,
	int priority,const char*routes){
	netd_connection*c=&n->connections[i];
	netd_link*l=&n->links[i];
	netd_profile*p=&n->profiles[i];
	strlcpy(l->id,id,sizeof(l->id));
	l->kernel.ifindex=i+2;
	l->present=l->admin_up=l->carrier=true;
	l->usb=i==1;
	l->routes=cJSON_Parse(routes);
	l->addresses=cJSON_Parse("[{\"family\":4,\"address\":\"192.0.2.2\"},"
		"{\"family\":6,\"address\":\"2001:db8::2\"}]");
	strlcpy(p->id,id,sizeof(p->id));
	strlcpy(p->type,type,sizeof(p->type));
	p->priority=priority;
	p->value=cJSON_Parse("{\"network\":{}}");
	strlcpy(c->profile,id,sizeof(c->profile));
	strlcpy(c->link,id,sizeof(c->link));
	strlcpy(c->state,"connected",sizeof(c->state));
}

int test_default_route(void){
	struct test_result r={0};
	netd*n=calloc(1,sizeof(*n));
	char error[128];
	if(!n)return ENOMEM;
	n->bus=-1;
	n->nlinks=n->nprofiles=n->nconnections=3;
	uplink(n,0,"ethernet","wired",0,
		"[{\"family\":4,\"destination\":\"0.0.0.0/0\",\"gateway\":\"192.0.2.1\",\"metric\":100,\"priority\":0}]");
	uplink(n,1,"usb","wired",5,
		"[{\"family\":4,\"destination\":\"0.0.0.0/0\",\"gateway\":\"198.51.100.1\",\"metric\":200,\"priority\":5}]");
	uplink(n,2,"wifi","wifi",10,
		"[{\"family\":4,\"destination\":\"0.0.0.0/0\",\"gateway\":\"203.0.113.1\",\"metric\":100,\"priority\":10},"
		"{\"family\":6,\"destination\":\"::/0\",\"gateway\":\"fe80::1\",\"metric\":600,\"priority\":10}]");
	for(size_t i=0;i<n->nlinks;i++)
		if(!n->links[i].routes||!n->links[i].addresses||!n->profiles[i].value){
			test_check(&r,false,"allocate default route fixtures");
			goto done;
		}
	test_check(&r,!netd_config_default(&n->config)&&
		netd_profile_metric(n,&n->profiles[0],&n->links[0])==100&&
		netd_profile_metric(n,&n->profiles[1],&n->links[1])==200&&
		netd_profile_metric(n,&n->profiles[2],&n->links[2])==600,
		"default route distinguishes Ethernet, USB and Wi-Fi metrics");
	if(!n->config)goto done;
	cJSON*policy=cJSON_GetObjectItemCaseSensitive(n->config,"policy");
	cJSON_ReplaceItemInObjectCaseSensitive(policy,"usb_metric",cJSON_CreateNumber(40));
	test_check(&r,!netd_config_validate(n,n->config,error,sizeof(error))&&
		netd_profile_metric(n,&n->profiles[1],&n->links[1])==40&&
		netd_profile_metric(n,&n->profiles[0],&n->links[0])==100,
		"USB default metric can be overridden independently");
	cJSON_ReplaceItemInObjectCaseSensitive(policy,"usb_metric",cJSON_CreateNumber(-1));
	test_check(&r,netd_config_validate(n,n->config,error,sizeof(error))==EINVAL,
		"reject a negative USB default metric");
	netd_route_policy(n);
	test_check(&r,n->connections[2].default4&&n->connections[2].default6&&
		!n->connections[0].default4,"default route uses installed metric then priority");
	n->links[2].carrier=false;
	netd_route_policy(n);
	test_check(&r,n->connections[0].default4&&!n->connections[2].eligible4&&
		!n->online6,"default route fails over per family on carrier loss");
	n->links[0].admin_up=false;
	netd_route_policy(n);
	test_check(&r,n->connections[1].default4&&!n->connections[0].eligible4,
		"default route ignores a link that is administratively down");
	n->links[2].carrier=true;
	cJSON_AddNumberToObject(n->links[2].routes->child,"valid_until_ms",1);
	netd_route_policy(n);
	test_check(&r,n->connections[1].default4&&n->connections[2].default6&&
		!n->connections[2].eligible4,"default route ignores an expired route");
	cJSON_AddBoolToObject(cJSON_GetObjectItemCaseSensitive(n->profiles[1].value,
		"network"),"never_default",true);
	netd_route_policy(n);
	test_check(&r,!n->online4&&n->online6&&!n->connections[1].default4,
		"default route respects the profile opt out");
	cJSON_DeleteItemFromObjectCaseSensitive(n->links[2].routes->child,"valid_until_ms");
	netd_route_policy(n);
	test_check(&r,n->connections[2].default4,"default route returns after recovery");
	cJSON_AddBoolToObject(n->links[2].addresses->child->next,"usable",false);
	netd_route_policy(n);
	test_check(&r,n->online4&&!n->online6,
		"default route needs a usable address in its own family");
done:
	for(size_t i=0;i<n->nlinks;i++){
		cJSON_Delete(n->links[i].routes);
		cJSON_Delete(n->links[i].addresses);
		cJSON_Delete(n->profiles[i].value);
	}
	cJSON_Delete(n->config);
	free(n);
	return r.failed;
}
