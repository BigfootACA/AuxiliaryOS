/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include"shared/network.h"

static void ifconfig_help(void){
	puts("Usage: ifconfig [-a] [INTERFACE] [ADDRESS] [netmask MASK] "
	     "[broadcast ADDRESS] [mtu MTU] [hw ether ADDRESS] [up|down]\n\n"
	     "Configure or display network interfaces.\n\n"
	     "  -a, --all       display all interfaces\n"
	     "  -h, --help      display this help and exit");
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

static uint32_t prefix_mask(unsigned prefix){
	return prefix?htonl(UINT32_MAX<<(32-prefix)):0;
}

static void show_one(int bus,cJSON*link){
	const char*name=net_json_string(link,"name","");
	bool up=net_json_bool(link,"admin_up",false);
	bool carrier=net_json_bool(link,"carrier",false);
	bool loopback=!strcmp(net_json_string(link,"kind",""),"loopback");
	char mac[32];
	unsigned short flags=(up?IFF_UP:0)|(carrier?IFF_RUNNING:0)|
		(loopback?IFF_LOOPBACK:0)|IFF_BROADCAST|IFF_MULTICAST;
	printf("%s: flags=%#x",name,flags);
	if(up)put(" UP");
	if(carrier)put(" RUNNING");
	if(loopback)put(" LOOPBACK");
	putchar('\n');
	cJSON*addresses=net_link_addresses(link);
	for(cJSON*item=addresses?addresses->child:NULL;item;item=item->next){
		uint32_t address,mask,broadcast;
		unsigned prefix=(unsigned)net_json_int(item,"prefix",0,0,32);
		char text[INET_ADDRSTRLEN];
		if(net_json_int(item,"family",0,0,6)!=4||
		   net_parse_ipv4(net_json_string(item,"address",""),&address)<0)continue;
		mask=prefix_mask(prefix);
		broadcast=address|~mask;
		printf("\tinet %s netmask %s broadcast %s\n",
			net_ipv4(address,text,sizeof(text))?:"?",
			net_ipv4(mask,text,sizeof(text))?:"?",
			net_ipv4(broadcast,text,sizeof(text))?:"?");
	}
	if(link_hardware(bus,link,mac,sizeof(mac)))printf("\tether %s\n",mac);
	printf("\tmtu %d\n",net_json_int(link,"mtu",0,0,65535));
}

static int show_all(int bus,bool all,const char*name){
	cJSON*root=NULL;
	int r;
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("interfaces");return 1;}
	for(cJSON*link=cJSON_GetObjectItemCaseSensitive(root,"links")->child;
	    link;link=link->next){
		if(name&&strcmp(name,net_json_string(link,"name","")))continue;
		if(!name&&!all&&!net_json_bool(link,"admin_up",false))continue;
		show_one(bus,link);
	}
	if(name&&!net_snapshot_link(root,name)){net_error("%s: no such device",name);r=1;}
	cJSON_Delete(root);
	return r?1:0;
}

static cJSON*find_address(cJSON*addresses,int family,const char*text){
	for(cJSON*item=addresses?addresses->child:NULL;item;item=item->next)
		if(net_json_int(item,"family",0,0,6)==family&&
		   (!text||!strcmp(net_json_string(item,"address",""),text)))return item;
	return NULL;
}

static int configure_link(int bus,const char*name,cJSON*args,uint32_t address,
	uint32_t mask,bool set_address,bool set_mask,bool set_mtu,uint32_t mtu,
	bool set_mac,const uint8_t*mac,bool change_up,bool up){
	cJSON*root=NULL,*link,*addresses,*item;
	unsigned prefix=0;
	int r;
	if((r=net_tool_find_link(bus,name,&root,&link))){
		errno=r;net_perror(name);return 1;
	}
	if(!args&&!(args=net_link_edit_args(link))){cJSON_Delete(root);return 1;}
	addresses=cJSON_GetObjectItemCaseSensitive(args,"addresses");
	if(set_address){
		char text[INET_ADDRSTRLEN];
		if(!set_mask){
			cJSON*found=find_address(addresses,4,NULL);
			if(found)prefix=(unsigned)net_json_int(found,"prefix",32,0,32);
			else prefix=32;
		}else{
			while(prefix<32&&(ntohl(mask)&(0x80000000U>>prefix)))prefix++;
			if(prefix==32&&mask!=htonl(UINT32_MAX))prefix=0;
		}
		item=cJSON_CreateObject();
		if(!item||!cJSON_AddNumberToObject(item,"family",4)||
		   !cJSON_AddStringToObject(item,"address",
			net_ipv4(address,text,sizeof(text))?:"0.0.0.0")||
		   !cJSON_AddNumberToObject(item,"prefix",prefix)){
			cJSON_Delete(item);cJSON_Delete(args);cJSON_Delete(root);return 1;
		}
		for(int i=cJSON_GetArraySize(addresses)-1;i>=0;i--)
			if(net_json_int(cJSON_GetArrayItem(addresses,i),"family",0,0,6)==4)
				cJSON_DeleteItemFromArray(addresses,i);
		cJSON_AddItemToArray(addresses,item);
	}else if(set_mask){
		item=find_address(addresses,4,NULL);
		if(!item){net_error("%s: no IPv4 address",name);cJSON_Delete(args);cJSON_Delete(root);return 1;}
		while(prefix<32&&(ntohl(mask)&(0x80000000U>>prefix)))prefix++;
		cJSON_DeleteItemFromObjectCaseSensitive(item,"prefix");
		cJSON_AddNumberToObject(item,"prefix",prefix);
	}
	if(set_mtu)cJSON_ReplaceItemInObjectCaseSensitive(args,"mtu",
		cJSON_CreateNumber(mtu));
	if(set_mac){
		char text[18];
		if(net_format_mac(mac,6,text,sizeof(text))){
			cJSON_Delete(args);cJSON_Delete(root);return 1;
		}
		cJSON_ReplaceItemInObjectCaseSensitive(args,"mac",cJSON_CreateString(text));
	}
	if(change_up)cJSON_ReplaceItemInObjectCaseSensitive(args,"up",
		cJSON_CreateBool(up));
	(void)set_mtu;
	if((r=net_tool_edit(bus,args,NULL))){errno=r;net_perror(name);r=1;}
	else r=0;
	cJSON_Delete(args);
	cJSON_Delete(root);
	return r;
}

int ifconfig_main(int argc,char **argv){
	static const struct option options[]={
		{"all",no_argument,NULL,'a'},{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option,bus;
	bool all=false;
	const char *name;
	uint32_t address=0,mask=0,broadcast=0,mtu=0;
	uint8_t mac[6];
	bool set_address=false,set_mask=false,set_broadcast=false,set_mtu=false;
	bool set_mac=false,change_up=false,up=false;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"ah",options,NULL))!=-1){
		if(option=='a')all=true;
		else if(option=='h'){ifconfig_help();return 0;}
		else {ifconfig_help();return 2;}
	}
	if((bus=ipcbus_create())<0){net_perror("ipcbus");return 1;}
	if(optind>=argc){int r=show_all(bus,all,NULL);ipcbus_destroy(bus);return r;}
	name=argv[optind++];
	if(optind>=argc){int r=show_all(bus,true,name);ipcbus_destroy(bus);return r;}
	while(optind<argc){
		const char *arg=argv[optind++];
		if(!strcmp(arg,"up")){change_up=true;up=true;continue;}
		if(!strcmp(arg,"down")){change_up=true;up=false;continue;}
		if(!strcmp(arg,"netmask")||!strcmp(arg,"broadcast")||
		   !strcmp(arg,"mtu")||!strcmp(arg,"hw")){
			const char *value;
			if(optind>=argc){net_error("%s: missing value",arg);ipcbus_destroy(bus);return 2;}
			value=argv[optind++];
			if(!strcmp(arg,"netmask")){
				if(net_parse_prefix(value,&mask,NULL)<0){net_error("invalid netmask '%s'",value);ipcbus_destroy(bus);return 2;}
				set_mask=true;
			}else if(!strcmp(arg,"broadcast")){
				if(net_parse_ipv4(value,&broadcast)<0){net_error("invalid broadcast '%s'",value);ipcbus_destroy(bus);return 2;}
				set_broadcast=true;
			}else if(!strcmp(arg,"mtu")){
				if(!net_parse_u32(value,&mtu,10)||!mtu){net_error("invalid mtu '%s'",value);ipcbus_destroy(bus);return 2;}
				set_mtu=true;
			}else{
				if(strcmp(value,"ether")||optind>=argc||net_parse_mac(argv[optind++],mac)<0){net_error("invalid hardware address");ipcbus_destroy(bus);return 2;}
				set_mac=true;
			}
			continue;
		}
		if(!set_address&&net_parse_ipv4(arg,&address)==0){set_address=true;continue;}
		net_error("unknown argument '%s'",arg);ipcbus_destroy(bus);return 2;
	}
	(void)set_broadcast;(void)broadcast;
	{
		int r=configure_link(bus,name,NULL,address,mask,set_address,set_mask,
			set_mtu,mtu,set_mac,mac,change_up,up);
		ipcbus_destroy(bus);
		return r;
	}
}
