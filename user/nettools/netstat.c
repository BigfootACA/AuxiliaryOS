/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include"shared/network.h"
#include<netdb.h>
#include<netinet/tcp.h>
#include<sys/mman.h>
#include<ipcbus-value.h>

typedef struct netstat_record{
	uint8_t local_address[16],remote_address[16];
	uint32_t transmit_queue,receive_queue;
	uint64_t inode;
	unsigned local_port,remote_port,state,uid;
	sa_family_t family;
	bool known_uid,has_remote;
}netstat_record;

typedef struct netstat_options{
	bool tcp,udp,protocol_selected;
	bool all,listening,numeric_hosts,numeric_ports;
	bool extended,programs,timers,wide,continuous;
	bool route,interfaces,ipv4,ipv6;
}netstat_options;

static void netstat_help(void){
	puts("Usage: netstat [OPTIONS]\n\n"
	     "Display network connections, routing tables, and interface statistics.\n\n"
	     "  -r, --route              display the routing table\n"
	     "  -i, --interfaces         display interface statistics\n"
	     "  -t, --tcp                display TCP sockets\n"
	     "  -u, --udp                display UDP sockets\n"
	     "  -l, --listening          display listening sockets\n"
	     "  -a, --all                display listening and connected sockets\n"
	     "  -n, --numeric            do not resolve hosts or ports\n"
	     "      --numeric-hosts      do not resolve host names\n"
	     "      --numeric-ports      do not resolve service names\n"
	     "  -e, --extend             display UID and socket inode\n"
	     "  -p, --programs           display PID/program column\n"
	     "  -o, --timers             display socket timers\n"
	     "  -W, --wide               do not truncate addresses\n"
	     "  -c, --continuous         refresh once per second\n"
	     "  -4, --inet               display IPv4 sockets\n"
	     "  -6, --inet6              display IPv6 sockets\n"
	     "  -V, --version            display version information and exit\n"
	     "  -h, --help               display this help and exit");
}

static const char*netstat_tcp_state(unsigned state){
	static const char*const names[]={
		"UNKNOWN","ESTABLISHED","SYN_SENT","SYN_RECV","FIN_WAIT1",
		"FIN_WAIT2","TIME_WAIT","CLOSE","CLOSE_WAIT","LAST_ACK",
		"LISTEN","CLOSING",
	};
	return state<ARRAYLEN(names)?names[state]:names[0];
}

static void netstat_endpoint_text(const netstat_record*record,bool local,
	const char*protocol,const netstat_options*options,char*buffer,size_t size){
	struct sockaddr_storage storage={0};
	struct sockaddr*address=(struct sockaddr*)&storage;
	socklen_t address_length;
	char host[NI_MAXHOST],service[NI_MAXSERV];
	unsigned port=local?record->local_port:record->remote_port;
	const uint8_t*raw=local?record->local_address:record->remote_address;
	int flags=0;
	if(!local&&!record->has_remote){strlcpy(buffer,"*:*",size);return;}
	if(record->family==AF_INET){
		struct sockaddr_in*inet=(struct sockaddr_in*)&storage;
		inet->sin_family=AF_INET;inet->sin_port=htons((uint16_t)port);
		memcpy(&inet->sin_addr,raw,sizeof(inet->sin_addr));
		address_length=sizeof(*inet);
	}else{
		struct sockaddr_in6*inet6=(struct sockaddr_in6*)&storage;
		inet6->sin6_family=AF_INET6;inet6->sin6_port=htons((uint16_t)port);
		memcpy(&inet6->sin6_addr,raw,sizeof(inet6->sin6_addr));
		address_length=sizeof(*inet6);
	}
	if(options->numeric_hosts)flags|=NI_NUMERICHOST;
	if(options->numeric_ports)flags|=NI_NUMERICSERV;
	if(!strncmp(protocol,"udp",3))flags|=NI_DGRAM;
	if(getnameinfo(address,address_length,host,sizeof(host),service,
		sizeof(service),flags)!=0){
		if(!inet_ntop(record->family,raw,host,sizeof(host)))
			strlcpy(host,"?",sizeof(host));
		snprintf(service,sizeof(service),"%u",port);
	}
	if(!port)strlcpy(service,"*",sizeof(service));
	snprintf(buffer,size,"%s:%s",host,service);
}

static bool netstat_show_record(const netstat_record*record,bool tcp,
	const netstat_options*options){
	bool listening=tcp?record->state==TCP_LISTEN:
		(!record->has_remote||!record->remote_port);
	if(options->all)return true;
	if(options->listening)return listening;
	return !listening;
}

static int socket_snapshot(int bus,bool processes,cJSON**out){
	ipcbus_result result={0};
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_shm_ref ref;
	void*map=NULL;
	int r;
	if(!args)return -1;
	ipcbus_value_set(args,"family",ipcbus_value_int(0));
	ipcbus_value_set(args,"protocol",ipcbus_value_string("all"));
	ipcbus_value_set(args,"processes",ipcbus_value_bool(processes));
	if(ipcbus_call_method(bus,NETD_BUS_PATH,"SocketSnapshot",args,&result)<0){
		r=-1;goto done;
	}
	if(result.status){errno=result.status<0?-result.status:result.status;r=-1;goto done;}
	if(!ipcbus_view_shm(ipcbus_view_get(result.value,"data"),&ref)){
		errno=ENODATA;r=-1;goto done;
	}
	if(ipcbus_shm_map(&ref,false,&map)<0){r=-1;goto done;}
	r=net_bus_to_json(ipcbus_view_root(map,ref.size,NULL),out)?-1:0;
	ipcbus_shm_unmap(&ref,map);
done:
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	return r;
}

static bool endpoint_address(cJSON*endpoint,uint8_t address[16],
	unsigned*port,sa_family_t family){
	const char*text=net_json_string(endpoint,"address",NULL);
	int value=net_json_int(endpoint,"port",0,0,65535);
	if(!text)return false;
	if((family==AF_INET&&inet_pton(AF_INET,text,address)!=1)||
	   (family==AF_INET6&&inet_pton(AF_INET6,text,address)!=1))return false;
	*port=(unsigned)value;
	return true;
}

static int netstat_sockets(const netstat_options*options){
	int width=options->wide?46:23,status=0,bus=ipcbus_create();
	cJSON*rows=NULL;
	if(bus<0)return 1;
	if(socket_snapshot(bus,options->programs,&rows)){
		net_perror("sockets");ipcbus_destroy(bus);return 1;
	}
	puts(options->all?
		"Active Internet connections (servers and established)":
		(options->listening?"Active Internet connections (only servers)":
		 "Active Internet connections (w/o servers)"));
	printf("Proto Recv-Q Send-Q %-*s %-*s State       ",
		width,"Local Address",width,"Foreign Address");
	if(options->extended)printf(" UID   Inode");
	if(options->programs)printf(" PID/Program name");
	if(options->timers)printf(" Timer");
	putchar('\n');
	for(cJSON*item=rows?rows->child:NULL;item;item=item->next){
		const char*protocol=net_json_string(item,"protocol","");
		bool tcp=!strcmp(protocol,"tcp");
		int family=net_json_int(item,"family",0,0,10);
		netstat_record record={0};
		cJSON*remote=cJSON_GetObjectItemCaseSensitive(item,"remote");
		char local[NI_MAXHOST+NI_MAXSERV+2],foreign[NI_MAXHOST+NI_MAXSERV+2];
		char timer[48]="off (0/0/0)";
		if((tcp&&!options->tcp)||(!tcp&&!options->udp))continue;
		if(family==2&&!options->ipv4)continue;
		if(family==10&&!options->ipv6)continue;
		record.family=family==10?AF_INET6:AF_INET;
		if(!endpoint_address(cJSON_GetObjectItemCaseSensitive(item,"local"),
			record.local_address,&record.local_port,record.family))continue;
		if(remote&&endpoint_address(remote,record.remote_address,
			&record.remote_port,record.family))record.has_remote=true;
		record.state=(unsigned)net_json_int(item,"state",0,0,255);
		record.receive_queue=(uint32_t)net_json_int(item,"rx_queue",0,0,INT_MAX);
		record.transmit_queue=(uint32_t)net_json_int(item,"tx_queue",0,0,INT_MAX);
		record.inode=(uint64_t)net_json_int(item,"inode",0,0,INT_MAX);
		if(cJSON_GetObjectItemCaseSensitive(item,"uid")){
			record.uid=(unsigned)net_json_int(item,"uid",0,0,INT_MAX);
			record.known_uid=true;
		}
		if(!netstat_show_record(&record,tcp,options))continue;
		netstat_endpoint_text(&record,true,protocol,options,local,sizeof(local));
		netstat_endpoint_text(&record,false,protocol,options,foreign,
			sizeof(foreign));
		printf("%-5s %6u %6u %-*s %-*s %-12s",tcp?"tcp6":"udp6",
			record.receive_queue,record.transmit_queue,width,local,width,foreign,
			tcp?netstat_tcp_state(record.state):
				(record.state==TCP_ESTABLISHED?"ESTABLISHED":""));
		if(options->extended){
			if(record.known_uid)printf(" %-5u",record.uid);
			else put(" -    ");
			printf(" %llu",(unsigned long long)record.inode);
		}
		if(options->programs)printf(" %-16s","-");
		if(options->timers)printf(" %-20s",timer);
		putchar('\n');
	}
	cJSON_Delete(rows);
	ipcbus_destroy(bus);
	return status;
}

static int netstat_interfaces(void){
	cJSON*root=NULL;
	int bus=ipcbus_create(),r;
	if(bus<0)return 1;
	if((r=net_tool_snapshot(bus,&root))){errno=r;net_perror("interfaces");ipcbus_destroy(bus);return 1;}
	puts("Iface             RX-OK RX-ERR RX-DRP      RX-B      TX-OK TX-ERR TX-DRP      TX-B");
	for(cJSON*link=cJSON_GetObjectItemCaseSensitive(root,"links")->child;
	    link;link=link->next)
		printf("%-12s %10s %6s %6s %9llu %10s %6s %6s %9llu\n",
			net_json_string(link,"name",""),"0","0","0",
			(unsigned long long)net_json_int(link,"rx_bytes",0,0,INT_MAX),
			"0","0","0",
			(unsigned long long)net_json_int(link,"tx_bytes",0,0,INT_MAX));
	cJSON_Delete(root);
	ipcbus_destroy(bus);
	return 0;
}

int netstat_main(int argc,char**argv){
	enum{OPT_NUMERIC_HOSTS=256,OPT_NUMERIC_PORTS};
	static const struct option options[]={
		{"route",no_argument,NULL,'r'},{"interfaces",no_argument,NULL,'i'},
		{"tcp",no_argument,NULL,'t'},{"udp",no_argument,NULL,'u'},
		{"listening",no_argument,NULL,'l'},{"all",no_argument,NULL,'a'},
		{"numeric",no_argument,NULL,'n'},
		{"numeric-hosts",no_argument,NULL,OPT_NUMERIC_HOSTS},
		{"numeric-ports",no_argument,NULL,OPT_NUMERIC_PORTS},
		{"extend",no_argument,NULL,'e'},{"programs",no_argument,NULL,'p'},
		{"timers",no_argument,NULL,'o'},{"wide",no_argument,NULL,'W'},
		{"continuous",no_argument,NULL,'c'},{"inet",no_argument,NULL,'4'},
		{"inet6",no_argument,NULL,'6'},{"version",no_argument,NULL,'V'},
		{"help",no_argument,NULL,'h'},{NULL,0,NULL,0},
	};
	netstat_options state={.tcp=true,.udp=true,.ipv4=true,.ipv6=true};
	int option,status;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"ritulanepocW46Vh",options,NULL))!=-1){
		switch(option){
			case 'r':state.route=true;break;
			case 'i':state.interfaces=true;break;
			case 't':
				if(!state.protocol_selected)state.tcp=state.udp=false;
				state.protocol_selected=state.tcp=true;break;
			case 'u':
				if(!state.protocol_selected)state.tcp=state.udp=false;
				state.protocol_selected=state.udp=true;break;
			case 'l':state.listening=true;break;
			case 'a':state.all=true;break;
			case 'n':state.numeric_hosts=state.numeric_ports=true;break;
			case OPT_NUMERIC_HOSTS:state.numeric_hosts=true;break;
			case OPT_NUMERIC_PORTS:state.numeric_ports=true;break;
			case 'e':state.extended=true;break;
			case 'p':state.programs=true;break;
			case 'o':state.timers=true;break;
			case 'c':state.continuous=true;break;
			case 'W':state.wide=true;break;
			case '4':state.ipv4=true,state.ipv6=false;break;
			case '6':state.ipv4=false,state.ipv6=true;break;
			case 'V':puts("netstat (AuxiliaryOS nettools) 1.0");return 0;
			case 'h':netstat_help();return 0;
			default:netstat_help();return 2;
		}
	}
	if(optind!=argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
	if(state.route){
		if(state.ipv6&&!state.ipv4){
			char*route6_argv[]={(char*)"ip",(char*)"-6",(char*)"route",
				(char*)"show",NULL};
			return ip_main(4,route6_argv);
		}
		char*route_argv[]={"route",state.numeric_hosts?"-n":NULL};
		return route_main(state.numeric_hosts?2:1,route_argv);
	}
	if(state.interfaces)return netstat_interfaces();
	status=netstat_sockets(&state);
	return status;
}
