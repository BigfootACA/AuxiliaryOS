/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include"shared/network.h"
#include<ipcbus-value.h>

static void arp_help(void){
	puts("Usage: arp [-an] [-i IFACE] [HOST]\n"
	     "       arp -s HOST HWADDR [temp|pub|perm] [-i IFACE]\n"
	     "       arp -d HOST [-i IFACE]\n\n"
	     "Manage the IPv4 ARP cache.\n\n"
	     "  -a, --all       display all entries\n"
	     "  -d, --delete    delete an entry\n"
	     "  -i, --device IFACE select interface\n"
	     "  -n, --numeric   display numeric addresses\n"
	     "  -s, --set       add or replace an entry\n"
	     "  -h, --help      display this help and exit");
}

static const char*neighbour_hardware(cJSON*item,char*text,size_t size){
	const char*hex=net_json_string(item,"hardware",NULL);
	uint8_t mac[6];
	if(!hex||strlen(hex)!=12)return NULL;
	for(size_t i=0;i<6;i++){
		unsigned value;
		char digit[3]={hex[i*2],hex[i*2+1],0};
		if(sscanf(digit,"%2x",&value)!=1)return NULL;
		mac[i]=(uint8_t)value;
	}
	strlcpy(text,"00:00:00:00:00:00",size);
	for(size_t i=0;i<6;i++)
		snprintf(text+i*3,i==5?3:4,i==5?"%02x":"%02x:",mac[i]);
	return text;
}

static int arp_show(const char *host_filter,const char *device_filter){
	cJSON*root=NULL;
	int bus=ipcbus_create(),r;
	if(bus<0)return 1;
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("arp");ipcbus_destroy(bus);return 1;}
	for(cJSON*link=cJSON_GetObjectItemCaseSensitive(root,"links")->child;
	    link;link=link->next){
		const char*name=net_json_string(link,"name","");
		cJSON*neighbours=cJSON_GetObjectItemCaseSensitive(link,"neighbours");
		if(device_filter&&strcmp(device_filter,name))continue;
		for(cJSON*item=neighbours?neighbours->child:NULL;item;item=item->next){
			const char*host=net_json_string(item,"address",NULL);
			char hardware[18];
			const char*mac=neighbour_hardware(item,hardware,sizeof(hardware));
			bool permanent=net_json_bool(item,"permanent",false);
			if(!host||net_json_int(item,"family",0,0,6)!=4)continue;
			if(host_filter&&strcmp(host_filter,host))continue;
			printf("? (%s) at %s [%s] on %s\n",host,mac?: "-",
				permanent?"PERM":"COM",name);
		}
	}
	cJSON_Delete(root);
	ipcbus_destroy(bus);
	return 0;
}

static int neighbour_call(int bus,cJSON*link,const char*method,
	const char*host,const char*hardware,bool permanent){
	char path[NETD_PATH_MAX];
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	uint8_t mac[6];
	int r;
	if(!args)return -1;
	ipcbus_value_set(args,"family",ipcbus_value_int(4));
	ipcbus_value_set(args,"address",ipcbus_value_string(host));
	if(hardware){
		if(net_parse_mac(hardware,mac)<0){ipcbus_value_free(args);errno=EINVAL;return -1;}
		ipcbus_value_set(args,"hardware",ipcbus_value_blob(mac,sizeof(mac)));
		ipcbus_value_set(args,"permanent",ipcbus_value_bool(permanent));
	}
	snprintf(path,sizeof(path),NETD_BUS_PATH "/Links/%s",
		net_json_string(link,"id",""));
	if(ipcbus_call_method(bus,path,method,args,&result)<0)r=-1;
	else if(result.status){errno=result.status<0?-result.status:result.status;r=-1;}
	else r=0;
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	return r;
}

static int arp_modify(bool deleting,const char *host,const char *hardware,
	const char *device,bool permanent){
	cJSON*root=NULL,*link;
	int bus=ipcbus_create(),r;
	if(bus<0)return 1;
	if(!host||net_parse_ipv4(host,(uint32_t[1]){0})<0){
		net_error("invalid host '%s'",host?: "");ipcbus_destroy(bus);return 2;
	}
	if(!deleting&&(!hardware||net_parse_mac(hardware,(uint8_t[6]){0})<0)){
		net_error("invalid hardware address");ipcbus_destroy(bus);return 2;
	}
	if((r=net_tool_find_link(bus,device,&root,&link))){
		errno=r;net_perror(device?: "arp");ipcbus_destroy(bus);return 1;
	}
	r=neighbour_call(bus,link,deleting?"DeleteNeighbour":"SetNeighbour",
		host,hardware,permanent);
	if(r<0)net_perror(deleting?"arp delete":"arp set");
	cJSON_Delete(root);
	ipcbus_destroy(bus);
	return r<0?1:0;
}

int arp_main(int argc,char **argv){
	static const struct option options[]={
		{"all",no_argument,NULL,'a'},{"delete",no_argument,NULL,'d'},
		{"device",required_argument,NULL,'i'},{"numeric",no_argument,NULL,'n'},
		{"set",no_argument,NULL,'s'},{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;bool all=false,deleting=false,setting=false,numeric=false;
	bool permanent=false;
	const char *device=NULL,*host=NULL,*hardware=NULL;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"adi:nsh",options,NULL))!=-1){
		switch(option){
			case 'a':all=true;break;case 'd':deleting=true;break;
			case 'i':device=optarg;break;case 'n':numeric=true;break;
			case 's':setting=true;break;case 'h':arp_help();return 0;
			default:arp_help();return 2;
		}
	}
	(void)all;(void)numeric;
	if(optind<argc)host=argv[optind++];
	if(setting){
		if(optind>=argc){net_error("missing hardware address");return 2;}
		hardware=argv[optind++];
		while(optind<argc){
			if(!strcmp(argv[optind],"perm")){permanent=true;optind++;}
			else if(!strcmp(argv[optind],"pub")||
				!strcmp(argv[optind],"temp"))optind++;
			else{net_error("unknown argument '%s'",argv[optind]);return 2;}
		}
	}else if(optind<argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
	if(setting||deleting)return arp_modify(deleting,host,hardware,device,permanent);
	return arp_show(host,device);
}
