/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include"shared/network.h"
#include<ipcbus-value.h>
#include<limits.h>

static void ip_help(void){
	puts("Usage: ip [OPTIONS] OBJECT [COMMAND [ARGUMENTS]]\n\n"
	     "Objects: link (l), address (a), route (r), neigh (n)\n\n"
	     "  -4                   use IPv4\n"
	     "  -6                   use IPv6\n"
	     "  -f, --family FAMILY  use inet or inet6\n"
	     "  -h, --help           display this help and exit\n\n"
	     "  --                   end global option processing\n\n"
	     "Use 'ip OBJECT help' for object-specific help.");
}

static void ip_link_help(void){
	puts("Usage: ip link show [IFACE]\n       ip link set DEV [up|down] [mtu N] [address MAC]\n\n"
	     "  -h, --help  display this help and exit");
}
static void ip_addr_help(void){
	puts("Usage: ip [-4|-6] address { show | list } [dev IFACE]\n"
	     "       ip [-4|-6] address add ADDRESS[/PREFIX] dev IFACE\n"
	     "       ip [-4|-6] address del ADDRESS[/PREFIX] dev IFACE\n\n"
	     "Show, add, or delete protocol addresses. Prefix defaults to 32 for\n"
	     "IPv4 and 128 for IPv6. OBJECT and COMMAND may be abbreviated.\n\n"
	     "  -h, --help  display this help and exit");
}
static void ip_route_help(void){
	puts("Usage: ip [-4|-6] route { show | list }\n"
	     "              [[to|root|match|exact] PREFIX|default]\n"
	     "              [[dev|oif] IFACE]\n"
	     "       ip -4 route get [to] ADDRESS [[dev|oif] IFACE] [from ADDRESS]\n"
	     "       ip [-4|-6] route { add | del } [to] PREFIX [via GATEWAY]\n"
	     "              [dev IFACE] [metric N]\n\n"
	     "Show, resolve, add, or delete routes. Prefix defaults to 32 for IPv4\n"
	     "and 128 for IPv6. OBJECT and COMMAND may be abbreviated.\n\n"
	     "  -h, --help  display this help and exit");
}
static void ip_neigh_help(void){
	puts("Usage: ip neigh show [dev IFACE]\n       ip neigh add|replace ADDRESS lladdr MAC dev IFACE\n       ip neigh del ADDRESS dev IFACE\n\n  -h, --help  display this help and exit");
}

static bool ip_help_requested(int argc,char **argv){
	for(int i=0;i<argc;i++)
		if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")||
		   !strcmp(argv[i],"help"))return true;
	return false;
}

static bool ip_word(const char*text,const char*word){
	size_t length;
	if(!text||!text[0]||!word)return false;
	length=strlen(text);
	return !strncmp(text,word,length);
}

enum ip_object_kind{IP_OBJECT_LINK,IP_OBJECT_ADDRESS,IP_OBJECT_ROUTE,IP_OBJECT_NEIGH};

static int ip_object_parse(const char*text){
	unsigned matches=0;int result=-1;
	if(!text||!text[0])return -1;
	if(ip_word(text,"link")||ip_word(text,"l"))matches++,result=IP_OBJECT_LINK;
	if(ip_word(text,"address")||ip_word(text,"addr")||ip_word(text,"a"))
		matches++,result=IP_OBJECT_ADDRESS;
	if(ip_word(text,"route")||ip_word(text,"r"))matches++,result=IP_OBJECT_ROUTE;
	if(ip_word(text,"neigh")||ip_word(text,"neighbor")||ip_word(text,"n"))
		matches++,result=IP_OBJECT_NEIGH;
	return matches==1?result:-1;
}

static int split_cidr(const char*text,int family,char*address,size_t size,
	unsigned*prefix){
	const char*slash=text?strchr(text,'/'):NULL;
	char*end;
	unsigned long value=family==4?32:128;
	if(!text||!address||(size_t)(slash?slash-text:strlen(text))>=size)return -1;
	memcpy(address,text,(size_t)(slash?slash-text:strlen(text)));
	address[slash?slash-text:strlen(text)]=0;
	if(slash){
		value=strtoul(slash+1,&end,10);
		if(*end||value>(unsigned)(family==4?32:128))return -1;
	}
	if((family==4&&net_parse_ipv4(address,(uint32_t[1]){0})<0)||
	   (family==6&&inet_pton(AF_INET6,address,(struct in6_addr[1]){0})!=1))
		return -1;
	*prefix=(unsigned)value;
	return 0;
}

static bool link_hardware(int bus,cJSON*link,char*text,size_t size){
	char path[NETD_PATH_MAX];
	ipcbus_result result={0};
	const void*data;
	size_t length=0;
	bool ok=false;
	snprintf(path,sizeof(path),NETD_BUS_PATH "/Links/%s",
		net_json_string(link,"id",""));
	if(ipcbus_read_property(bus,path,"Info",&result)<0)return false;
	data=ipcbus_view_blob(ipcbus_view_get(result.value,"hardware"),&length);
	if(data&&length==6)ok=!net_format_mac(data,length,text,size);
	ipcbus_result_release(bus,&result);
	return ok;
}

static void ip_link_flag(unsigned flags,unsigned bit,const char*name,bool*first){
	if(!(flags&bit))return;
	printf("%s%s",*first?"":",",name);
	*first=false;
}

static void ip_print_link(int bus,cJSON*link){
	const char*name=net_json_string(link,"name","");
	const char*kind=net_json_string(link,"kind","unknown");
	bool up=net_json_bool(link,"admin_up",false);
	bool carrier=net_json_bool(link,"carrier",false);
	bool loopback=!strcmp(kind,"loopback");
	unsigned flags=(up?IFF_UP:0)|(carrier?IFF_RUNNING:0)|
		(loopback?IFF_LOOPBACK:0)|IFF_BROADCAST|IFF_MULTICAST;
	bool first=true;
	char mac[32];
	{
		cJSON*kernel=cJSON_GetObjectItemCaseSensitive(link,"kernel");
		printf("%u: %s: <",(unsigned)net_json_int(kernel,"ifindex",0,0,INT_MAX),
		name);
	}
	if(!loopback&&up&&!carrier)ip_link_flag(flags,IFF_UP,"NO-CARRIER",&first);
	ip_link_flag(flags,IFF_LOOPBACK,"LOOPBACK",&first);
	ip_link_flag(flags,IFF_BROADCAST,"BROADCAST",&first);
	ip_link_flag(flags,IFF_MULTICAST,"MULTICAST",&first);
	ip_link_flag(flags,IFF_UP,"UP",&first);
	ip_link_flag(flags,IFF_RUNNING,"LOWER_UP",&first);
	printf("> mtu %d qdisc noqueue state %s mode DEFAULT group default qlen 1000\n",
		net_json_int(link,"mtu",0,0,65535),
		loopback?"UNKNOWN":(carrier?"UP":"DOWN"));
	if(link_hardware(bus,link,mac,sizeof(mac)))
		printf("    link/%s %s brd ff:ff:ff:ff:ff:ff\n",loopback?"loopback":"ether",mac);
}

static int link_show(int bus,int argc,char **argv){
	const char*name=NULL;
	cJSON*root=NULL;
	int r;
	if(ip_help_requested(argc,argv)){ip_link_help();return 0;}
	if(argc){
		if(argc==1)name=argv[0];
		else if(argc==2&&!strcmp(argv[0],"dev"))name=argv[1];
		else {net_error("invalid link selector");return 2;}
	}
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("interfaces");return 1;}
	for(cJSON*link=cJSON_GetObjectItemCaseSensitive(root,"links")->child;
	    link;link=link->next){
		if(name&&strcmp(name,net_json_string(link,"name","")))continue;
		ip_print_link(bus,link);
	}
	if(name&&!net_snapshot_link(root,name)){net_error("%s: no such device",name);r=1;}
	cJSON_Delete(root);
	return r?1:0;
}

static int link_set(int bus,int argc,char **argv){
	const char*name=NULL;
	uint32_t mtu=0;
	uint8_t mac[6];
	bool set_up=false,up=false,set_mtu=false,set_mac=false;
	cJSON*root=NULL,*link,*args=NULL;
	int r;
	if(ip_help_requested(argc,argv)){ip_link_help();return 0;}
	if(argc<2||strcmp(argv[0],"dev")){name=argc?argv[0]:NULL;argv++,argc--;}
	else name=argv[1],argv+=2,argc-=2;
	if(!name){net_error("missing device");return 2;}
	while(argc){
		const char*key=*argv++;argc--;
		if(!strcmp(key,"up")||!strcmp(key,"down"))set_up=true,up=!strcmp(key,"up");
		else if(!strcmp(key,"mtu")){
			if(!argc||!net_parse_u32(*argv,&mtu,10)){net_error("invalid mtu");return 2;}
			argv++,argc--,set_mtu=true;
		}else if(!strcmp(key,"address")){
			if(!argc||net_parse_mac(*argv,mac)<0){net_error("invalid address");return 2;}
			argv++,argc--,set_mac=true;
		}else if(!strcmp(key,"arp")||!strcmp(key,"promisc")){
			net_error("link %s is not exposed by netd",key);return 5;
		}else{net_error("unknown link option '%s'",key);return 2;}
	}
	if((r=net_tool_find_link(bus,name,&root,&link))){errno=r;net_perror(name);return 1;}
	if(!(args=net_link_edit_args(link))){cJSON_Delete(root);return 1;}
	if(set_up)cJSON_ReplaceItemInObjectCaseSensitive(args,"up",cJSON_CreateBool(up));
	if(set_mtu)cJSON_ReplaceItemInObjectCaseSensitive(args,"mtu",cJSON_CreateNumber(mtu));
	if(set_mac){
		char text[18];
		if(net_format_mac(mac,6,text,sizeof(text))){
			cJSON_Delete(args);cJSON_Delete(root);return 1;
		}
		cJSON_ReplaceItemInObjectCaseSensitive(args,"mac",cJSON_CreateString(text));
	}
	if((r=net_tool_edit(bus,args,NULL))){errno=r;net_perror(name);r=1;}else r=0;
	cJSON_Delete(args);cJSON_Delete(root);
	return r;
}

static void ip_print_address(const cJSON*item,const char*name){
	const char*address=net_json_string(item,"address","");
	int prefix=net_json_int(item,"prefix",0,0,128);
	int family=net_json_int(item,"family",0,0,10);
	if(family==4){
		uint32_t value,mask,broadcast;
		char broadcast_text[INET_ADDRSTRLEN];
		if(net_parse_ipv4(address,&value)<0)return;
		mask=prefix?htonl(UINT32_MAX<<(32-prefix)):0;
		broadcast=value|~mask;
		printf("    inet %s/%d",address,prefix);
		if(prefix<31)printf(" brd %s",
			net_ipv4(broadcast,broadcast_text,sizeof(broadcast_text))?:"?");
		printf(" scope global %s %s\n",net_json_string(item,"origin","static"),name);
	}else{
		bool link_local=!strncasecmp(address,"fe80:",5)||!strcmp(address,"::1");
		printf("    inet6 %s/%d scope %s %s %s\n",address,prefix,
			link_local?"link":"global",net_json_string(item,"origin","static"),name);
	}
}

static int addr_show(int bus,int family,int argc,char **argv){
	const char*filter=NULL;
	cJSON*root=NULL;
	int r;
	if(ip_help_requested(argc,argv)){ip_addr_help();return 0;}
	if(argc){
		if(argc==1)filter=argv[0];
		else if(argc==2&&!strcmp(argv[0],"dev"))filter=argv[1];
		else {net_error("invalid address selector");return 2;}
	}
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("addresses");return 1;}
	for(cJSON*link=cJSON_GetObjectItemCaseSensitive(root,"links")->child;
	    link;link=link->next){
		cJSON*addresses;
		bool shown=false;
		if(filter&&strcmp(filter,net_json_string(link,"name","")))continue;
		addresses=net_link_addresses(link);
		for(cJSON*item=addresses?addresses->child:NULL;item;item=item->next)
			if(net_json_int(item,"family",0,0,10)==family)shown=true;
		if(!shown&&filter)continue;
		ip_print_link(bus,link);
		for(cJSON*item=addresses?addresses->child:NULL;item;item=item->next)
			if(net_json_int(item,"family",0,0,10)==family)
				ip_print_address(item,net_json_string(link,"name",""));
	}
	if(filter&&!net_snapshot_link(root,filter)){net_error("%s: no such device",filter);r=1;}
	cJSON_Delete(root);
	return r?1:0;
}

static bool address_matches(const cJSON*item,int family,const char*address,
	unsigned prefix){
	return net_json_int(item,"family",0,0,10)==family&&
		!strcmp(net_json_string(item,"address",""),address)&&
		(unsigned)net_json_int(item,"prefix",0,0,128)==prefix;
}

static int addr_modify(int bus,int family,int argc,char**argv,bool deleting){
	const char*text=NULL,*name=NULL;
	char address[128];
	unsigned prefix;
	cJSON*root=NULL,*link,*args=NULL,*addresses;
	int r;
	if(ip_help_requested(argc,argv)){ip_addr_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		if(!strcmp(argv[i],"dev")){
			if(name||++i>=argc){net_error("dev: missing or duplicate device");return 2;}
			name=argv[i];
		}else if(!text)text=argv[i];
		else {net_error("unknown address option '%s'",argv[i]);return 2;}
	}
	if(!text||split_cidr(text,family,address,sizeof(address),&prefix)<0){
		net_error("invalid address");return 2;
	}
	if(!name){net_error("expected dev IFACE");return 2;}
	if((r=net_tool_find_link(bus,name,&root,&link))){errno=r;net_perror(name);return 1;}
	if(!(args=net_link_edit_args(link))){cJSON_Delete(root);return 1;}
	addresses=cJSON_GetObjectItemCaseSensitive(args,"addresses");
	{
		int found=-1;
		for(int i=0;i<cJSON_GetArraySize(addresses);i++)
			if(address_matches(cJSON_GetArrayItem(addresses,i),family,
				address,prefix))found=i;
		if(deleting){
			if(found<0){errno=ENOENT;net_perror(address);r=1;goto out;}
			cJSON_DeleteItemFromArray(addresses,found);
		}else if(found<0){
			cJSON*item=cJSON_CreateObject();
			cJSON_AddNumberToObject(item,"family",family);
			cJSON_AddStringToObject(item,"address",address);
			cJSON_AddNumberToObject(item,"prefix",prefix);
			cJSON_AddItemToArray(addresses,item);
		}
	}
	if((r=net_tool_edit(bus,args,NULL))){errno=r;net_perror(name);r=1;}else r=0;
out:
	cJSON_Delete(args);cJSON_Delete(root);
	return r;
}

static bool route_contains(const char*destination,const char*address){
	char network[128];
	unsigned prefix;
	uint32_t net,addr,mask;
	if(!destination||!address||strchr(address,':'))return false;
	if(split_cidr(destination,4,network,sizeof(network),&prefix)||prefix>32)return false;
	if(net_parse_ipv4(network,&net)<0||net_parse_ipv4(address,&addr)<0)return false;
	mask=prefix?htonl(UINT32_MAX<<(32-prefix)):0;
	return (net&mask)==(addr&mask);
}

static bool route_exact(const char*destination,const char*target,
	unsigned target_prefix){
	char network[128];
	unsigned prefix;
	if(split_cidr(destination,4,network,sizeof(network),&prefix))return false;
	return prefix==target_prefix&&!strcmp(network,target);
}

static int route_show(int bus,int family,int argc,char**argv){
	const char *device=NULL,*target=NULL;
	char target_address[128]="0.0.0.0";
	unsigned target_prefix=family==4?32:128;
	bool contains=false;
	cJSON*root=NULL;
	int r;
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		if(!strcmp(argv[i],"dev")||!strcmp(argv[i],"oif")){
			if(++i>=argc){net_error("%s: missing device",argv[i-1]);return 2;}
			device=argv[i];continue;
		}
		if(!strcmp(argv[i],"to")||!strcmp(argv[i],"root")||
		   !strcmp(argv[i],"match")||!strcmp(argv[i],"exact")){
			if(++i>=argc){net_error("%s: missing prefix",argv[i-1]);return 2;}
			target=argv[i];contains=strcmp(argv[i-1],"exact")!=0;
		}else if(!target)target=argv[i],contains=true;
		else{net_error("unknown route selector '%s'",argv[i]);return 2;}
	}
	if(target&&strcmp(target,"default")&&split_cidr(target,family,
		target_address,sizeof(target_address),&target_prefix)<0){
		net_error("invalid route prefix '%s'",target);return 2;
	}
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("routes");return 1;}
	for(cJSON*link=cJSON_GetObjectItemCaseSensitive(root,"links")->child;
	    link;link=link->next){
		cJSON*routes=net_link_routes(link);
		const char*name=net_json_string(link,"name","");
		if(device&&strcmp(device,name))continue;
		for(cJSON*item=routes?routes->child:NULL;item;item=item->next){
			const char*destination=net_json_string(item,"destination","");
			const char*gateway=net_json_string(item,"gateway",NULL);
			const char*source=net_json_string(item,"source",NULL);
			if(net_json_int(item,"family",0,0,10)!=family)continue;
			if(target&&!strcmp(target,"default")){
				char network[128];unsigned prefix;
				if(split_cidr(destination,family,network,sizeof(network),&prefix)||prefix)continue;
			}else if(target){
				if(contains){if(!route_contains(destination,target_address))continue;}
				else if(!route_exact(destination,target_address,target_prefix))continue;
			}
			printf("%s",destination);
			if(gateway)printf(" via %s",gateway);
			printf(" dev %s",name);
			printf(" proto %s",net_json_string(item,"origin","kernel"));
			if(!gateway)put(" scope link");
			if(source)printf(" src %s",source);
			if(net_json_int(item,"metric",0,0,32766))printf(" metric %d",
				net_json_int(item,"metric",0,0,32766));
			putchar('\n');
		}
	}
	cJSON_Delete(root);
	return 0;
}

static cJSON*find_route(cJSON*routes,const char*destination){
	for(int i=0;routes&&i<cJSON_GetArraySize(routes);i++)
		if(!strcmp(net_json_string(cJSON_GetArrayItem(routes,i),
			"destination",""),destination))return cJSON_GetArrayItem(routes,i);
	return NULL;
}

static cJSON*find_link_for(cJSON*root,const char*device,const char*gateway){
	cJSON*links=cJSON_GetObjectItemCaseSensitive(root,"links"),*fallback=NULL;
	for(cJSON*link=links?links->child:NULL;link;link=link->next){
		if(device)return !strcmp(net_json_string(link,"name",""),device)?link:NULL;
		if(!strcmp(net_json_string(link,"kind",""),"loopback"))continue;
		cJSON*addresses=net_link_addresses(link);
		for(cJSON*item=addresses?addresses->child:NULL;item;item=item->next){
			const char*address=net_json_string(item,"address",NULL);
			if(gateway&&address&&net_json_int(item,"family",0,0,10)==4&&
			   route_contains(gateway,address))return link;
		}
		if(!fallback)fallback=link;
	}
	return device?NULL:fallback;
}

static int route_modify(int bus,int family,int argc,char**argv,bool deleting){
	const char*target=NULL,*gateway=NULL,*device=NULL;
	char destination[160],network[128];
	unsigned prefix=family==4?32:128;
	unsigned metric=family==4?1280:1024;
	bool have_gateway=false;
	cJSON*root=NULL,*link,*args=NULL,*routes;
	int r;
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		const char*key=argv[i];
		if(!strcmp(key,"--"))continue;
		if(!target&&!strcmp(key,"default")){target=key;continue;}
		if(!target&&!strcmp(key,"to")){if(++i>=argc){net_error("to: missing prefix");return 2;}target=argv[i];continue;}
		if(!target&&strcmp(key,"via")&&strcmp(key,"gw")&&strcmp(key,"dev")&&strcmp(key,"metric")){target=key;continue;}
		if(!strcmp(key,"via")||!strcmp(key,"gw")){
			if(have_gateway||++i>=argc){net_error("%s: invalid or duplicate gateway",key);return 2;}
			gateway=argv[i];have_gateway=true;
		}else if(!strcmp(key,"dev")){
			if(device||++i>=argc){net_error("dev: missing or duplicate device");return 2;}
			device=argv[i];
		}else if(!strcmp(key,"metric")){
			uint32_t value;
			if(++i>=argc||!net_parse_u32(argv[i],&value,10)||value>32766){net_error("metric: invalid value");return 2;}
			metric=value;
		}else{net_error("unknown route option '%s'",key);return 2;}
	}
	if(!target){net_error("missing route prefix");return 2;}
	if(!strcmp(target,"default"))snprintf(destination,sizeof(destination),
		family==4?"0.0.0.0/0":"::/0");
	else if(split_cidr(target,family,network,sizeof(network),&prefix)<0){
		net_error("invalid route prefix '%s'",target);return 2;
	}else snprintf(destination,sizeof(destination),"%s/%u",network,prefix);
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("routes");return 1;}
	link=find_link_for(root,device,gateway);
	if(!link){errno=ENODEV;net_perror(device?: "route link");r=1;goto out;}
	if(!(args=net_link_edit_args(link))){r=1;goto out;}
	routes=cJSON_GetObjectItemCaseSensitive(args,"routes");
	if(deleting){
		cJSON*item=find_route(routes,destination);
		if(!item){errno=ESRCH;net_perror(destination);r=1;goto out;}
		for(int i=0;i<cJSON_GetArraySize(routes);i++)
			if(cJSON_GetArrayItem(routes,i)==item){cJSON_DeleteItemFromArray(routes,i);break;}
	}else{
		cJSON*item=cJSON_CreateObject();
		cJSON_AddNumberToObject(item,"family",family);
		cJSON_AddStringToObject(item,"destination",destination);
		cJSON_AddNumberToObject(item,"metric",metric);
		if(gateway)cJSON_AddStringToObject(item,"gateway",gateway);
		cJSON_AddItemToArray(routes,item);
	}
	if((r=net_tool_edit(bus,args,NULL))){errno=r;net_perror("route");r=1;}else r=0;
out:
	cJSON_Delete(args);cJSON_Delete(root);
	return r;
}

static int route_get(int bus,int argc,char**argv){
	const char*device=NULL,*target=NULL;
	ipcbus_value*args=NULL;
	ipcbus_result result={0};
	int r;
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		if(!strcmp(argv[i],"to")){if(++i>=argc){net_error("to: missing address");return 2;}target=argv[i];}
		else if(!strcmp(argv[i],"oif")||!strcmp(argv[i],"dev")){
			if(++i>=argc){net_error("%s: missing device",argv[i-1]);return 2;}
			device=argv[i];
		}else if(!strcmp(argv[i],"from")){if(++i>=argc){net_error("from: missing address");return 2;}}
		else if(!target)target=argv[i];
		else{net_error("unknown route get option '%s'",argv[i]);return 2;}
	}
	if(!target||net_parse_ipv4(target,(uint32_t[1]){0})<0){
		net_error("invalid route address");return 2;
	}
	if(!(args=ipcbus_value_map()))return 1;
	ipcbus_value_set(args,"address",ipcbus_value_string(target));
	if(device)ipcbus_value_set(args,"link",ipcbus_value_string(device));
	if(ipcbus_call_method(bus,NETD_BUS_PATH,"RouteGet",args,&result)<0)r=-1;
	else if(result.status){errno=result.status<0?-result.status:result.status;r=-1;}
	else{
		ipcbus_view route=ipcbus_view_get(result.value,"route");
		const char*gateway=ipcbus_view_string(ipcbus_view_get(route,
			"gateway"),NULL);
		const char*source=ipcbus_view_string(ipcbus_view_get(route,
			"source"),NULL);
		if(route.at){
			printf("%s",target);
			if(gateway)printf(" via %s",gateway);
			if(device)printf(" dev %s",device);
			if(source)printf(" src %s",source);
			putchar('\n');
			r=0;
		}else{errno=ENETUNREACH;r=-1;}
	}
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	if(r<0)net_perror("route get");
	return r<0?1:0;
}

static int neigh_show(int bus,int argc,char**argv){
	const char *device=NULL,*host=NULL;
	cJSON*root=NULL;
	int r;
	if(ip_help_requested(argc,argv)){ip_neigh_help();return 0;}
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"dev")){
			if(device||++i>=argc){net_error("dev: missing or duplicate device");return 2;}
			device=argv[i];
		}else if(!host)host=argv[i];
		else{net_error("unknown neigh selector '%s'",argv[i]);return 2;}
	}
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("neighbours");return 1;}
	for(cJSON*link=cJSON_GetObjectItemCaseSensitive(root,"links")->child;
	    link;link=link->next){
		cJSON*neighbours=cJSON_GetObjectItemCaseSensitive(link,"neighbours");
		const char*name=net_json_string(link,"name","");
		if(device&&strcmp(device,name))continue;
		for(cJSON*item=neighbours?neighbours->child:NULL;item;item=item->next){
			const char*address=net_json_string(item,"address","");
			const char*hardware=net_json_string(item,"hardware","");
			if(net_json_int(item,"family",0,0,10)!=4)continue;
			if(host&&strcmp(host,address))continue;
			printf("%s lladdr %s dev %s\n",address,hardware,name);
		}
	}
	cJSON_Delete(root);
	return 0;
}

static int neigh_modify(int bus,int argc,char**argv,bool deleting){
	const char *host=NULL,*device=NULL,*hardware=NULL;
	uint8_t mac[6];
	cJSON*root=NULL,*link;
	char path[NETD_PATH_MAX];
	ipcbus_value*args=NULL;
	ipcbus_result result={0};
	int r;
	if(!strcmp(argv[0],"del"))deleting=true;
	else if(strcmp(argv[0],"add")&&strcmp(argv[0],"replace")){
		net_error("unknown neigh command '%s'",argv[0]);return 2;
	}
	for(int i=1;i<argc;i++){
		if(!host){host=argv[i];continue;}
		if(!strcmp(argv[i],"lladdr")){
			if(hardware||++i>=argc){net_error("lladdr: missing or duplicate address");return 2;}
			hardware=argv[i];
		}else if(!strcmp(argv[i],"dev")){
			if(device||++i>=argc){net_error("dev: missing or duplicate device");return 2;}
			device=argv[i];
		}else{net_error("unknown neigh option '%s'",argv[i]);return 2;}
	}
	if(!host||!device||(!deleting&&(!hardware||net_parse_mac(hardware,mac)<0))){
		net_error("neigh requires ADDRESS dev IFACE and lladdr MAC");return 2;
	}
	if(deleting&&hardware){net_error("lladdr is not valid for neigh del");return 2;}
	if((r=net_tool_find_link(bus,device,&root,&link))){errno=r;net_perror(device);return 1;}
	if(!(args=ipcbus_value_map())){cJSON_Delete(root);return 1;}
	ipcbus_value_set(args,"family",ipcbus_value_int(4));
	ipcbus_value_set(args,"address",ipcbus_value_string(host));
	if(!deleting){
		ipcbus_value_set(args,"hardware",ipcbus_value_blob(mac,sizeof(mac)));
		ipcbus_value_set(args,"permanent",ipcbus_value_bool(true));
	}
	snprintf(path,sizeof(path),NETD_BUS_PATH "/Links/%s",
		net_json_string(link,"id",""));
	if(ipcbus_call_method(bus,path,deleting?"DeleteNeighbour":"SetNeighbour",
		args,&result)<0)r=-1;
	else if(result.status){errno=result.status<0?-result.status:result.status;r=-1;}
	else r=0;
	if(r<0)net_perror(deleting?"neigh del":"neigh add");
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	cJSON_Delete(root);
	return r<0?1:0;
}

int ip_main(int argc,char **argv){
	static const struct option options[]={
		{"family",required_argument,NULL,'f'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option,bus,family=AF_INET,result;
	const char*object;
	int object_kind;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"46f:h",options,NULL))!=-1){
		if(option=='h'){ip_help();return 0;}
		if(option=='4'){family=AF_INET;continue;}
		if(option=='6'){family=AF_INET6;continue;}
		if(option=='f'){
			if(!strcmp(optarg,"inet")||!strcmp(optarg,"ipv4")||!strcmp(optarg,"4"))family=AF_INET;
			else if(!strcmp(optarg,"inet6")||!strcmp(optarg,"ipv6")||!strcmp(optarg,"6"))family=AF_INET6;
			else{net_error("unknown address family '%s'",optarg);return 2;}
			continue;
		}
		ip_help();return 2;
	}
	if(optind>=argc){ip_help();return 2;}
	object=argv[optind++];
	if((object_kind=ip_object_parse(object))<0){net_error("unknown or ambiguous object '%s'",object);return 2;}
	if(ip_help_requested(argc-optind,argv+optind)){
		if(object_kind==IP_OBJECT_LINK)ip_link_help();
		else if(object_kind==IP_OBJECT_ADDRESS)ip_addr_help();
		else if(object_kind==IP_OBJECT_ROUTE)ip_route_help();
		else ip_neigh_help();
		return 0;
	}
	if((bus=ipcbus_create())<0){net_perror("ipcbus");return 1;}
	if(object_kind==IP_OBJECT_LINK){
		if(optind<argc&&ip_word(argv[optind],"show")&&strlen(argv[optind])>=2)
			result=link_show(bus,argc-optind-1,argv+optind+1);
		else if(optind<argc&&ip_word(argv[optind],"set")&&strlen(argv[optind])>=2)
			result=link_set(bus,argc-optind-1,argv+optind+1);
		else result=link_show(bus,argc-optind,argv+optind);
	}else if(object_kind==IP_OBJECT_ADDRESS){
		if(optind>=argc||ip_word(argv[optind],"show")||ip_word(argv[optind],"list"))
			result=addr_show(bus,family==AF_INET6?6:4,
				optind<argc?argc-optind-1:0,optind<argc?argv+optind+1:NULL);
		else if(ip_word(argv[optind],"add"))
			result=addr_modify(bus,family==AF_INET6?6:4,
				argc-optind-1,argv+optind+1,false);
		else if(ip_word(argv[optind],"delete"))
			result=addr_modify(bus,family==AF_INET6?6:4,
				argc-optind-1,argv+optind+1,true);
		else result=addr_show(bus,family==AF_INET6?6:4,argc-optind,argv+optind);
	}else if(object_kind==IP_OBJECT_ROUTE){
		if(optind<argc&&!strcmp(argv[optind],"--"))optind++;
		if(optind>=argc)result=route_show(bus,family==AF_INET6?6:4,0,NULL);
		else if(ip_word(argv[optind],"show")||ip_word(argv[optind],"list"))
			result=route_show(bus,family==AF_INET6?6:4,argc-optind-1,argv+optind+1);
		else if(ip_word(argv[optind],"add"))
			result=route_modify(bus,family==AF_INET6?6:4,
				argc-optind-1,argv+optind+1,false);
		else if(ip_word(argv[optind],"delete"))
			result=route_modify(bus,family==AF_INET6?6:4,
				argc-optind-1,argv+optind+1,true);
		else if(ip_word(argv[optind],"get")){
			if(family==AF_INET6){net_error("route get is not valid with family inet6");result=2;}
			else result=route_get(bus,argc-optind-1,argv+optind+1);
		}else result=route_show(bus,family==AF_INET6?6:4,argc-optind,argv+optind);
	}else if(family==AF_INET6){
		net_error("neigh is not valid with family inet6");result=2;
	}else if(optind<argc&&!strcmp(argv[optind],"show")){
		result=neigh_show(bus,argc-optind,argv+optind);
	}else if(optind<argc&&(!strcmp(argv[optind],"add")||
		!strcmp(argv[optind],"replace")||!strcmp(argv[optind],"del"))){
		result=neigh_modify(bus,argc-optind,argv+optind,
			!strcmp(argv[optind],"del"));
	}else result=neigh_show(bus,argc-optind,argv+optind);
	ipcbus_destroy(bus);
	return result;
}
