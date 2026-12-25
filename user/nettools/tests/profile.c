/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../netd/netd.h"
#include"tests.h"

static int test_tether_config(void){
	static const char text[]=
		"{\"id\":\"share\",\"profile\":\"wired-default\",\"interface\":\"lan0\","
		"\"uplink\":\"wan0\",\"address\":\"192.168.50.1/24\","
		"\"pool_start\":\"192.168.50.10\",\"pool_end\":\"192.168.50.20\","
		"\"reservations\":[]}";
	struct test_result r={0};
	static netd n;
	cJSON*server=cJSON_Parse(text),*servers;
	char error[160];
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!server||netd_config_default(&n.config)){
		cJSON_Delete(server);
		return 1;
	}
	servers=cJSON_GetObjectItemCaseSensitive(n.config,"dhcp_servers");
	cJSON_AddItemToArray(servers,server);
	test_check(&r,!netd_config_validate(&n,n.config,error,sizeof(error)),
		"accept a DHCP server with a separate tether uplink");
	n.nlinks=1;
	n.links[0].present=true;
	n.links[0].kernel.ifindex=7;
	n.links[0].kernel.incarnation=13;
	strlcpy(n.links[0].name,"lan0",sizeof(n.links[0].name));
	strlcpy(n.links[0].id,"l7_13",sizeof(n.links[0].id));
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	netd_dhcp_server_write(&n,&w);
	ipcbus_write_array_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length)){
		ipcbus_view first=ipcbus_view_at(ipcbus_view_root(data,length,NULL),0);
		const char*router=ipcbus_view_string(ipcbus_view_get(first,"router"),NULL);
		test_check(&r,router&&!strcmp(router,"192.168.50.1"),
			"advertise the local masquerade gateway as the DHCP router");
	}else test_check(&r,false,"encode tether DHCP server configuration");
	ipcbus_writer_fini(&w);
	n.nprofiles=1;
	strlcpy(n.profiles[0].id,"wired",sizeof(n.profiles[0].id));
	n.profiles[0].value=cJSON_Parse("{\"network\":{\"dhcp\":true}}");
	strlcpy(n.connections[0].profile,"wired",sizeof(n.connections[0].profile));
	strlcpy(n.connections[0].link,"l7_13",sizeof(n.connections[0].link));
	test_check(&r,!netd_connection_dhcp(&n,&n.connections[0]),
		"run no DHCP client on a link that serves DHCP");
	cJSON_AddBoolToObject(server,"enabled",false);
	test_check(&r,netd_connection_dhcp(&n,&n.connections[0]),
		"run the DHCP client again once the server is disabled");
	cJSON_DeleteItemFromObjectCaseSensitive(server,"enabled");
	cJSON_Delete(n.profiles[0].value);
	n.profiles[0].value=NULL;
	n.nprofiles=0;
	cJSON_AddStringToObject(server,"router","192.168.50.2");
	test_check(&r,netd_config_validate(&n,n.config,error,sizeof(error))!=0,
		"reject a separate DHCP router on a tethered subnet");
	cJSON_DeleteItemFromObjectCaseSensitive(server,"router");
	cJSON_ReplaceItemInObjectCaseSensitive(server,"uplink",cJSON_CreateString("lan0"));
	test_check(&r,netd_config_validate(&n,n.config,error,sizeof(error))!=0,
		"reject using a downstream link as its own uplink");
	cJSON_ReplaceItemInObjectCaseSensitive(server,"uplink",cJSON_CreateString("l7_13"));
	test_check(&r,netd_config_validate(&n,n.config,error,sizeof(error))!=0,
		"resolve the downstream ID before rejecting a self-uplink");
	cJSON_ReplaceItemInObjectCaseSensitive(server,"interface",cJSON_CreateString("l7_13"));
	cJSON_ReplaceItemInObjectCaseSensitive(server,"uplink",cJSON_CreateString("lan0"));
	test_check(&r,netd_config_validate(&n,n.config,error,sizeof(error))!=0,
		"resolve the downstream name before rejecting a self-uplink");
	cJSON_Delete(n.config);
	n.config=NULL;
	return (int)r.failed;
}

static cJSON*first_profile(cJSON*config){
	return cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(config,
		"profiles"),0);
}

static cJSON*network(cJSON*profile){
	return cJSON_GetObjectItemCaseSensitive(profile,"network");
}

static bool accepts(cJSON*config){
	char error[256]="";
	return !netd_config_validate(NULL,config,error,sizeof(error));
}

static bool accepts_mutation(cJSON*config,void(*mutate)(cJSON*)){
	cJSON*copy=cJSON_Duplicate(config,1);
	bool ok;
	if(!copy)return false;
	mutate(copy);
	ok=accepts(copy);
	cJSON_Delete(copy);
	return ok;
}

static void add_unknown_root(cJSON*c){
	cJSON_AddStringToObject(c,"unexpected","value");
}

static void add_unknown_network(cJSON*c){
	cJSON_AddStringToObject(network(first_profile(c)),"unexpected","value");
}

static void add_duplicate_id(cJSON*c){
	cJSON*profiles=cJSON_GetObjectItemCaseSensitive(c,"profiles");
	cJSON_AddItemToArray(profiles,cJSON_Duplicate(first_profile(c),1));
}

static void bad_profile_id(cJSON*c){
	cJSON_ReplaceItemInObjectCaseSensitive(first_profile(c),"id",
		cJSON_CreateString("bad/id"));
}

static void bad_interface(cJSON*c){
	cJSON_ReplaceItemInObjectCaseSensitive(network(first_profile(c)),
		"interface",cJSON_CreateString("eth?"));
}

static void bad_mac(cJSON*c){
	cJSON_AddStringToObject(network(first_profile(c)),"mac",
		"not-a-hardware-address");
}

static void good_mac(cJSON*c){
	cJSON_AddStringToObject(network(first_profile(c)),"mac",
		"02:00:00:12:34:56");
}

static void bad_gateway(cJSON*c){
	cJSON*routes=cJSON_GetObjectItemCaseSensitive(network(first_profile(c)),
		"routes");
	cJSON*route=cJSON_CreateObject();
	cJSON_AddStringToObject(route,"destination","default");
	cJSON_AddStringToObject(route,"gateway","not-an-address");
	cJSON_AddItemToArray(routes,route);
}

static void mismatched_gateway(cJSON*c){
	cJSON*routes=cJSON_GetObjectItemCaseSensitive(network(first_profile(c)),
		"routes");
	cJSON*route=cJSON_CreateObject();
	cJSON_AddStringToObject(route,"destination","192.0.2.0/24");
	cJSON_AddStringToObject(route,"gateway","2001:db8::1");
	cJSON_AddItemToArray(routes,route);
}

static void bad_client_id(cJSON*c){
	cJSON*client=cJSON_GetObjectItemCaseSensitive(network(first_profile(c)),
		"dhcp_client");
	cJSON_AddStringToObject(client,"client_id_hex","abc");
}

static void uppercase_client_id(cJSON*c){
	cJSON*client=cJSON_GetObjectItemCaseSensitive(network(first_profile(c)),
		"dhcp_client");
	cJSON_AddStringToObject(client,"client_id_hex","AABB");
}

static void good_client_id(cJSON*c){
	cJSON*client=cJSON_GetObjectItemCaseSensitive(network(first_profile(c)),
		"dhcp_client");
	cJSON_AddStringToObject(client,"client_id_hex","01aabb");
}

static void add_ipv4_address(cJSON*c){
	cJSON*addresses=cJSON_GetObjectItemCaseSensitive(network(first_profile(c)),
		"addresses");
	cJSON_AddItemToArray(addresses,cJSON_CreateString("192.0.2.2/24"));
}

static void add_ipv6_address(cJSON*c){
	cJSON*addresses=cJSON_GetObjectItemCaseSensitive(network(first_profile(c)),
		"addresses");
	cJSON_AddItemToArray(addresses,cJSON_CreateString("2001:db8::2/64"));
}

static void wait_without_dhcp(cJSON*c){
	cJSON*net=network(first_profile(c));
	cJSON_ReplaceItemInObjectCaseSensitive(net,"dhcp",cJSON_CreateBool(false));
	cJSON_ReplaceItemInObjectCaseSensitive(net,"dhcp-wait",
		cJSON_CreateBool(true));
}

static void bad_ipv6_mtu(cJSON*c){
	cJSON*net=network(first_profile(c));
	cJSON*ipv6=cJSON_GetObjectItemCaseSensitive(net,"ipv6");
	cJSON_ReplaceItemInObjectCaseSensitive(ipv6,"required",
		cJSON_CreateBool(true));
	cJSON_AddNumberToObject(net,"mtu",1200);
}

static int test_dns_text(void){
	static netd n;
	struct test_result r={0};
	char text[128];
	size_t used=0;
	memset(&n,0,sizeof(n));
	n.nconnections=1;
	strlcpy(n.connections[0].link,"l1_1",sizeof(n.connections[0].link));
	n.connections[0].default4=true;
	n.connections[0].lease=cJSON_CreateObject();
	cJSON*servers=cJSON_AddArrayToObject(n.connections[0].lease,"dns");
	for(unsigned i=1;i<=20;i++){
		char address[32];
		snprintf(address,sizeof(address),"192.0.2.%u",i);
		cJSON_AddItemToArray(servers,cJSON_CreateString(address));
	}
	test_check(&r,!netd_dns_build(&n,text,sizeof(text),&used),
		"build a bounded resolv.conf");
	test_check(&r,used>0&&used<sizeof(text)&&!text[used]&&
		text[used-1]=='\n',"truncate resolv.conf on a line boundary");
	test_check(&r,strstr(text,"\nnameserver 127.0.0.1\n")!=NULL&&
		!strstr(text,"192.0.2."),
		"point resolv.conf at the local resolver");
	cJSON_Delete(n.connections[0].lease);
	return (int)r.failed;
}

static int test_never_default_routes(void){
	static const char text[]=
		"[{\"destination\":\"64.0.0.0/2\",\"gateway\":\"192.0.2.1\"},"
		"{\"destination\":\"192.0.2.0/24\",\"gateway\":\"192.0.2.1\"}]";
	struct test_result r={0};
	cJSON*routes=cJSON_Parse(text);
	ipcbus_writer w;
	const void*data=NULL;
	size_t length=0;
	ipcbus_view root,routes_view;
	const char*destination=NULL;
	int err=-1;
	bool ok=false;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"routes");
	ipcbus_write_array_begin(&w);
	if(routes)err=netd_write_routes(&w,routes,true,100,0,0);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!err)err=ipcbus_writer_finish(&w,&data,&length);
	if(!err){
		root=ipcbus_view_root(data,length,NULL);
		routes_view=ipcbus_view_get(root,"routes");
		destination=ipcbus_view_string(ipcbus_view_get(
			ipcbus_view_at(routes_view,0),"destination"),NULL);
		ok=ipcbus_view_count(routes_view)==1&&destination&&
			!strcmp(destination,"192.0.2.0/24");
	}
	test_check(&r,ok,
		"never_default drops static routes that cover the default");
	ipcbus_writer_fini(&w);
	cJSON_Delete(routes);
	return (int)r.failed;
}

/* The configuration a DNS change commits stays the daemon's. */
static int test_dns_set(void){
	struct test_result r={0};
	static netd n={.bus=-1};
	cJSON*value,*profile,*dns;
	char error[160]="";
	if(netd_config_default(&n.config))return 1;
	n.config_revision=(uint64_t)net_json_int(n.config,"revision",1,1,INT_MAX);
	profile=cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(n.config,"profiles"),0);
	dns=cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(profile,"network"),"dns");
	if(!dns)cJSON_AddObjectToObject(cJSON_GetObjectItemCaseSensitive(profile,"network"),"dns");
	value=cJSON_CreateObject();
	cJSON_AddStringToObject(value,"profile",net_json_string(profile,"id",""));
	uint64_t revision=n.config_revision;
	test_check(&r,!netd_dns_set(&n,value,(int)revision,error,sizeof(error)),"set the DNS servers of a profile");
	test_check(&r,n.config_revision==revision+1&&
		net_json_int(n.config,"revision",1,1,INT_MAX)==(int)revision+1&&
		!netd_config_validate(&n,n.config,error,sizeof(error)),"the committed configuration is still held");
	cJSON_Delete(value);
	cJSON_Delete(n.config);
	n.config=NULL;
	return (int)r.failed;
}

int test_profile(void){
	struct test_result r={0};
	cJSON*config=NULL;
	r.failed+=(unsigned)test_dns_set();
	r.failed+=(unsigned)test_dns_text();
	r.failed+=(unsigned)test_tether_config();
	r.failed+=(unsigned)test_never_default_routes();
	test_check(&r,!netd_config_default(&config),
		"create the default configuration");
	test_check(&r,config&&accepts(config),"accept the default configuration");
	ipcbus_value*encoded=NULL;
	test_check(&r,config&&!net_json_to_bus(config,&encoded)&&encoded,
		"encode the default configuration for confd");
	ipcbus_value_free(encoded);
	test_check(&r,!accepts_mutation(config,add_unknown_root),
		"reject unknown root keys");
	test_check(&r,!accepts_mutation(config,add_unknown_network),
		"reject unknown network keys");
	test_check(&r,!accepts_mutation(config,add_duplicate_id),
		"reject duplicate profile IDs");
	test_check(&r,!accepts_mutation(config,bad_profile_id),
		"reject profile IDs that are unsafe in bus paths");
	test_check(&r,!accepts_mutation(config,bad_interface),
		"reject unsupported interface pattern syntax");
	test_check(&r,!accepts_mutation(config,bad_mac),
		"reject malformed permanent MAC overrides");
	test_check(&r,accepts_mutation(config,good_mac),
		"accept a valid permanent MAC override");
	test_check(&r,!accepts_mutation(config,bad_gateway),
		"reject a non-address route gateway");
	test_check(&r,!accepts_mutation(config,mismatched_gateway),
		"reject a route gateway from the wrong family");
	test_check(&r,!accepts_mutation(config,bad_client_id),
		"reject an odd-length DHCP client ID");
	test_check(&r,!accepts_mutation(config,uppercase_client_id),
		"reject non-canonical DHCP client ID hex");
	test_check(&r,accepts_mutation(config,good_client_id),
		"accept an even-length lowercase DHCP client ID");
	test_check(&r,!accepts_mutation(config,add_ipv4_address),
		"reject static IPv4 together with DHCPv4");
	test_check(&r,accepts_mutation(config,add_ipv6_address),
		"accept static IPv6 together with DHCPv4");
	test_check(&r,!accepts_mutation(config,wait_without_dhcp),
		"require DHCP when dhcp-wait is enabled");
	test_check(&r,!accepts_mutation(config,bad_ipv6_mtu),
		"require an IPv6-safe MTU when IPv6 is required");
	{
		cJSON*net=cJSON_CreateObject();
		cJSON*client=cJSON_CreateObject();
		test_check(&r,net&&client,"allocate DHCP option test objects");
		if(net&&client){
			cJSON_AddItemToObject(net,"dhcp_client",client);
			test_check(&r,netd_dhcp_use_routes(net)&&netd_dhcp_use_mtu(net),
				"use DHCP routes and MTU by default");
			cJSON_AddBoolToObject(client,"use_routes",false);
			cJSON_AddBoolToObject(client,"use_mtu",false);
			test_check(&r,!netd_dhcp_use_routes(net)&&!netd_dhcp_use_mtu(net),
				"honor DHCP route and MTU opt-outs");
		}else cJSON_Delete(client);
		cJSON_Delete(net);
	}
	test_check(&r,netd_route_is_default("default")&&
		netd_route_is_default("0.0.0.0/0")&&
		netd_route_is_default("::/0")&&
		netd_route_is_default("0.0.0.0/1")&&
		netd_route_is_default("128.0.0.0/1")&&
		!netd_route_is_default("192.0.2.0/24")&&
		!netd_route_is_default("defaults")&&!netd_route_is_default(NULL),
		"recognize default routes and their half-space splits");
	test_check(&r,
		netd_route_covers_default("0.0.0.0/2")&&
		netd_route_covers_default("64.0.0.0/2")&&
		netd_route_covers_default("128.0.0.0/2")&&
		netd_route_covers_default("192.0.0.0/2")&&
		netd_route_covers_default("0.0.0.0/7")&&
		netd_route_covers_default("::/2")&&
		!netd_route_covers_default("0.0.0.0/8")&&
		!netd_route_covers_default("10.0.0.0/8")&&
		!netd_route_covers_default("192.0.2.0/24")&&
		!netd_route_covers_default("2001:db8::/32")&&
		!netd_route_covers_default("garbage/3"),
		"drop every short prefix that can stand in for a default route");
	cJSON_Delete(config);
	printf("nettools profile test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}
