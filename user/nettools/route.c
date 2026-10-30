/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include"shared/network.h"
#include<limits.h>

static void route_help(void){
	puts("Usage: route [-n] [-A inet] [add|del] TARGET [netmask MASK] "
	     "[gw GATEWAY] [dev IFACE] [metric N]\n\n"
	     "Show or modify the IPv4 routing table.\n\n"
	     "  -n, --numeric    show numeric addresses\n"
	     "  -A, --family inet use IPv4\n"
	     "  -h, --help       display this help and exit");
}

static uint32_t route_default_netmask(uint32_t address){
	uint32_t host=ntohl(address),mask;
	if(IN_CLASSA(host))mask=0xff000000U;
	else if(IN_CLASSB(host))mask=0xffff0000U;
	else mask=0xffffff00U;
	if((host&~mask)==0)return htonl(mask);
	if((host&0xffU)==0)return htonl(0xffffff00U);
	return htonl(UINT32_MAX);
}

static unsigned route_prefix(uint32_t mask){
	unsigned prefix=0;
	uint32_t value=ntohl(mask);
	while(prefix<32&&(value&(0x80000000U>>prefix)))prefix++;
	return prefix;
}

static int split_cidr(const char*text,char*address,size_t size,unsigned*prefix){
	const char*slash=text?strchr(text,'/'):NULL;
	char*end;
	unsigned long value;
	if(!slash||(size_t)(slash-text)>=size)return -1;
	memcpy(address,text,(size_t)(slash-text));
	address[slash-text]=0;
	value=strtoul(slash+1,&end,10);
	if(*end||value>32)return -1;
	*prefix=(unsigned)value;
	return 0;
}

static int route_show(void){
	cJSON*root=NULL;
	int bus=ipcbus_create(),r;
	if(bus<0)return 1;
	if((r=net_tool_snapshot(bus,&root))){
		errno=r;net_perror("route");ipcbus_destroy(bus);return 1;
	}
	for(cJSON*link=cJSON_GetObjectItemCaseSensitive(root,"links")->child;
	    link;link=link->next){
		const char*name=net_json_string(link,"name","");
		cJSON*routes=net_link_routes(link);
		for(cJSON*item=routes?routes->child:NULL;item;item=item->next){
			const char*destination=net_json_string(item,"destination","");
			const char*gateway=net_json_string(item,"gateway",NULL);
			char address[INET_ADDRSTRLEN]="0.0.0.0",mask_text[INET_ADDRSTRLEN];
			unsigned prefix=0;
			uint32_t mask=0;
			unsigned flags=RTF_UP;
			if(net_json_int(item,"family",0,0,6)!=4)continue;
			if(split_cidr(destination,address,sizeof(address),&prefix))continue;
			mask=prefix?htonl(UINT32_MAX<<(32-prefix)):0;
			if(gateway)flags|=RTF_GATEWAY;
			if(prefix==32)flags|=RTF_HOST;
			printf("%-16s %-16s %-16s %-8x %-6u %s\n",address,
				gateway?: "0.0.0.0",net_ipv4(mask,mask_text,
				sizeof(mask_text))?:"0.0.0.0",flags,
				(unsigned)net_json_int(item,"metric",0,0,32766),name);
		}
	}
	cJSON_Delete(root);
	ipcbus_destroy(bus);
	return 0;
}

static bool address_matches_gateway(cJSON*link,uint32_t gateway){
	cJSON*addresses=net_link_addresses(link);
	for(cJSON*item=addresses?addresses->child:NULL;item;item=item->next){
		const char*text=net_json_string(item,"address",NULL);
		unsigned prefix=(unsigned)net_json_int(item,"prefix",0,0,32);
		uint32_t address,mask;
		if(net_json_int(item,"family",0,0,6)!=4||!text||
		   net_parse_ipv4(text,&address)<0)continue;
		mask=prefix?htonl(UINT32_MAX<<(32-prefix)):0;
		if((address&mask)==(gateway&mask))return true;
	}
	return false;
}

static cJSON*find_link(cJSON*root,const char*device,uint32_t gateway,
	bool have_gateway){
	cJSON*links=cJSON_GetObjectItemCaseSensitive(root,"links");
	cJSON*fallback=NULL;
	for(cJSON*link=links?links->child:NULL;link;link=link->next){
		if(device){
			if(!strcmp(net_json_string(link,"name",""),device))return link;
			continue;
		}
		if(!strcmp(net_json_string(link,"kind",""),"loopback"))continue;
		if(have_gateway&&address_matches_gateway(link,gateway))return link;
		if(!fallback)fallback=link;
	}
	return device?NULL:fallback;
}

static int route_index(cJSON*routes,const char*destination){
	for(int i=0;routes&&i<cJSON_GetArraySize(routes);i++)
		if(!strcmp(net_json_string(cJSON_GetArrayItem(routes,i),
			"destination",""),destination))return i;
	return -1;
}

static int route_modify(int argc,char **argv,bool deleting){
	char target[INET_ADDRSTRLEN]={0},destination[40];
	const char*device=NULL;
	uint32_t address=0,mask=0,gateway=0,metric=0;
	bool host=false,network=false,have_gateway=false,have_mask=false;
	cJSON*root=NULL,*link,*args=NULL,*routes;
	int bus=ipcbus_create(),r;
	if(bus<0)return 1;
	if(argc<1){net_error("missing route target");r=2;goto out;}
	if(!strcmp(argv[0],"-net")||!strcmp(argv[0],"net")){network=true;argv++;argc--;}
	else if(!strcmp(argv[0],"-host")||!strcmp(argv[0],"host")){host=true;argv++;argc--;}
	if(argc<1){net_error("invalid route target");r=2;goto out;}
	if(!strcmp(argv[0],"default"))address=0,network=true;
	else if(net_parse_ipv4(argv[0],&address)<0){net_error("invalid route target");r=2;goto out;}
	strlcpy(target,argv[0],sizeof(target));argv++;argc--;
	while(argc){
		const char *key=argv[0],*value;
		if(!strcmp(key,"netmask")||!strcmp(key,"gw")||
		   !strcmp(key,"gateway")||!strcmp(key,"dev")||!strcmp(key,"metric")){
			if(argc<2){net_error("%s: missing value",key);r=2;goto out;}
			value=argv[1];argv+=2;argc-=2;
			if(!strcmp(key,"netmask")){
				if(net_parse_prefix(value,&mask,NULL)<0){net_error("invalid netmask");r=2;goto out;}
				have_mask=true;
			}else if(!strcmp(key,"gw")||!strcmp(key,"gateway")){
				if(net_parse_ipv4(value,&gateway)<0){net_error("invalid gateway");r=2;goto out;}
				have_gateway=true;
			}else if(!strcmp(key,"dev"))device=value;
			else if(!net_parse_u32(value,&metric,10)||metric>32766){
				net_error("invalid metric");r=2;goto out;
			}
		}else{net_error("unknown argument '%s'",key);r=2;goto out;}
	}
	if(!have_mask)mask=host?htonl(UINT32_MAX):
		address?(network?route_default_netmask(address):htonl(UINT32_MAX)):0;
	if(host)mask=htonl(UINT32_MAX);
	{
		char text[INET_ADDRSTRLEN];
		unsigned prefix=route_prefix(mask);
		if(!address)snprintf(destination,sizeof(destination),"0.0.0.0/0");
		else snprintf(destination,sizeof(destination),"%s/%u",
			net_ipv4(address,text,sizeof(text))?:"0.0.0.0",prefix);
	}
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("route");goto out;}
	link=find_link(root,device,gateway,have_gateway);
	if(!link){errno=ENODEV;net_perror(device?: "route link");r=1;goto out;}
	if(!(args=net_link_edit_args(link))){r=1;goto out;}
	routes=cJSON_GetObjectItemCaseSensitive(args,"routes");
	if(deleting){
		int index=route_index(routes,destination);
		if(index<0){errno=ESRCH;net_perror("route");r=1;goto out;}
		cJSON_DeleteItemFromArray(routes,index);
	}else{
		cJSON*item=cJSON_CreateObject();
		if(!item||!cJSON_AddNumberToObject(item,"family",4)||
		   !cJSON_AddStringToObject(item,"destination",destination)||
		   !cJSON_AddNumberToObject(item,"metric",(double)metric)){
			cJSON_Delete(item);r=1;goto out;
		}
		if(have_gateway){
			char text[INET_ADDRSTRLEN];
			cJSON_AddStringToObject(item,"gateway",
				net_ipv4(gateway,text,sizeof(text))?:"0.0.0.0");
		}
		cJSON_AddItemToArray(routes,item);
	}
	if((r=net_tool_edit(bus,args,NULL))){errno=r;net_perror("route");r=1;goto out;}
	r=0;
out:
	cJSON_Delete(args);
	cJSON_Delete(root);
	ipcbus_destroy(bus);
	return r;
}

int route_main(int argc,char **argv){
	static const struct option options[]={
		{"numeric",no_argument,NULL,'n'},{"family",required_argument,NULL,'A'},
		{"help",no_argument,NULL,'h'},{NULL,0,NULL,0},
	};
	int option;bool numeric=false;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"nA:eh",options,NULL))!=-1){
		if(option=='n')numeric=true;
		else if(option=='A'){if(strcmp(optarg,"inet")){net_error("unsupported address family '%s'",optarg);return 2;}}
		else if(option=='e')continue;
		else if(option=='h'){route_help();return 0;}
		else {route_help();return 2;}
	}
	(void)numeric;
	if(optind>=argc)return route_show();
	if(!strcmp(argv[optind],"add")||!strcmp(argv[optind],"del"))
		return route_modify(argc-optind-1,argv+optind+1,
			!strcmp(argv[optind],"del"));
	if(!strcmp(argv[optind],"-n"))return route_show();
	net_error("unknown command '%s'",argv[optind]);
	return 2;
}
