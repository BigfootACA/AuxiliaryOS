/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<netdb.h>
#include<netinet/tcp.h>

#define NETSTAT_FILE_LIMIT (8U*1024U*1024U)

typedef struct netstat_record{
	uint8_t local_address[16],remote_address[16];
	uint32_t transmit_queue,receive_queue,timer_when,retransmits;
	uint64_t inode;
	unsigned local_port,remote_port,state,uid,timer_active;
	sa_family_t family;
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

static char*netstat_read_all(const char*path){
	char*data=NULL;
	size_t used=0,capacity=4096;
	int fd=open(path,O_RDONLY);
	if(fd<0)return NULL;
	if(!(data=malloc(capacity))){close(fd);return NULL;}
	for(;;){
		ssize_t got;
		if(used+1==capacity){
			char*grown;
			if(capacity>=NETSTAT_FILE_LIMIT){
				free(data),close(fd),errno=EOVERFLOW;
				return NULL;
			}
			capacity=MIN(capacity*2U,(size_t)NETSTAT_FILE_LIMIT);
			if(!(grown=realloc(data,capacity))){free(data);close(fd);return NULL;}
			data=grown;
		}
		got=read(fd,data+used,capacity-used-1);
		if(got<0&&errno==EINTR)continue;
		if(got<0){free(data);close(fd);return NULL;}
		if(!got)break;
		used+=(size_t)got;
	}
	data[used]=0;
	close(fd);
	return data;
}

static size_t netstat_words(char*line,char**words,size_t capacity){
	size_t count=0;
	char*at=line;
	while(at&&*at){
		while(*at&&isspace((unsigned char)*at))at++;
		if(!*at)break;
		if(count<capacity)words[count]=at;
		count++;
		while(*at&&!isspace((unsigned char)*at))at++;
		if(*at)*at++=0;
	}
	return count;
}

static bool netstat_hex(const char*text,uint64_t limit,uint64_t*out){
	char*end;
	unsigned long value;
	if(!text||!*text)return false;
	errno=0,value=strtoul(text,&end,16);
	if(errno||*end||(uint64_t)value>limit)return false;
	if(out)*out=(uint64_t)value;
	return true;
}

static bool netstat_endpoint(
	char*word,uint8_t address[16],unsigned*port,sa_family_t family
){
	char*colon=strrchr(word,':');
	uint64_t p;
	if(!colon||colon==word||!colon[1])return false;
	*colon++=0;
	if(!netstat_hex(colon,UINT16_MAX,&p))return false;
	memzero(address,16);
	if(family==AF_INET){
		uint64_t value;
		uint32_t raw;
		if(strlen(word)!=8||!netstat_hex(word,UINT32_MAX,&value))return false;
		raw=(uint32_t)value;
		memcpy(address,&raw,sizeof(raw));
	}else if(family==AF_INET6){
		if(strlen(word)!=32)return false;
		for(size_t i=0;i<4;i++){
			char part[9];
			uint64_t value;
			uint32_t raw;
			memcpy(part,word+i*8,8),part[8]=0;
			if(!netstat_hex(part,UINT32_MAX,&value))return false;
			raw=(uint32_t)value;
			memcpy(address+i*4,&raw,sizeof(raw));
		}
	}else return false;
	*port=(unsigned)p;
	return true;
}

static bool netstat_record_parse(
	char*line,netstat_record*out,sa_family_t family
){
	char*words[16];
	char*colon,*timer_colon;
	uint64_t value,tx,rx,timer,tr,when;
	if(!out||netstat_words(line,words,ARRAYLEN(words))<10||
	   !(colon=strchr(words[4],':'))||!(timer_colon=strchr(words[5],':')))
		return false;
	*colon++=0;
	*timer_colon++=0;
	if(!netstat_endpoint(words[1],out->local_address,&out->local_port,family)||
	   !netstat_endpoint(words[2],out->remote_address,&out->remote_port,family)||
	   !netstat_hex(words[3],UINT8_MAX,&value))return false;
	out->family=family;
	out->state=(unsigned)value;
	if(!netstat_hex(words[4],UINT32_MAX,&tx)||
	   !netstat_hex(colon,UINT32_MAX,&rx))return false;
	out->transmit_queue=(uint32_t)tx,out->receive_queue=(uint32_t)rx;
	if(!netstat_hex(words[5],UINT8_MAX,&timer)||
	   !netstat_hex(timer_colon,UINT32_MAX,&when)||
	   !netstat_hex(words[6],UINT32_MAX,&tr))return false;
	out->timer_active=(unsigned)timer,out->timer_when=(uint32_t)when;
	out->retransmits=(uint32_t)tr;
	errno=0,out->uid=(unsigned)strtoul(words[7],NULL,10);
	if(errno)return false;
	errno=0,out->inode=(uint64_t)strtoull(words[9],NULL,10);
	return !errno;
}

static void netstat_timer_text(
	const netstat_record*record,char*buffer,size_t capacity
){
	const char*name;
	switch(record->timer_active){
	case 0:name="off";break;
	case 1:name="on";break;
	case 2:name="keepalive";break;
	case 3:name="timewait";break;
	case 4:name="persist";break;
	default:name="unknown";break;
	}
	snprintf(buffer,capacity,"%s (%u/%u/%u)",name,record->timer_when,
		record->retransmits,0U);
}

static const char*netstat_tcp_state(unsigned state){
	static const char*const names[]={
		"UNKNOWN","ESTABLISHED","SYN_SENT","SYN_RECV","FIN_WAIT1",
		"FIN_WAIT2","TIME_WAIT","CLOSE","CLOSE_WAIT","LAST_ACK",
		"LISTEN","CLOSING",
	};
	return state<ARRAYLEN(names)?names[state]:names[0];
}

static void netstat_endpoint_text(
	const netstat_record*record,bool local,const char*protocol,
	const netstat_options*options,char*buffer,size_t size
){
	struct sockaddr_storage storage={0};
	struct sockaddr*address=(struct sockaddr*)&storage;
	socklen_t address_length;
	char host[NI_MAXHOST],service[NI_MAXSERV];
	unsigned port=local?record->local_port:record->remote_port;
	int flags=0;
	if(record->family==AF_INET){
		struct sockaddr_in*inet=(struct sockaddr_in*)&storage;
		inet->sin_family=AF_INET;
		inet->sin_port=htons((uint16_t)port);
		memcpy(&inet->sin_addr,local?record->local_address:
			record->remote_address,sizeof(inet->sin_addr));
		address_length=sizeof(*inet);
	}else{
		struct sockaddr_in6*inet6=(struct sockaddr_in6*)&storage;
		inet6->sin6_family=AF_INET6;
		inet6->sin6_port=htons((uint16_t)port);
		memcpy(&inet6->sin6_addr,local?record->local_address:
			record->remote_address,sizeof(inet6->sin6_addr));
		address_length=sizeof(*inet6);
	}
	if(options->numeric_hosts)flags|=NI_NUMERICHOST;
	if(options->numeric_ports)flags|=NI_NUMERICSERV;
	if(!strncmp(protocol,"udp",3))flags|=NI_DGRAM;
	if(getnameinfo(address,address_length,
	   host,sizeof(host),service,sizeof(service),flags)!=0){
		const void*raw=local?(const void*)record->local_address:
			(const void*)record->remote_address;
		if(!inet_ntop(record->family,raw,host,sizeof(host)))
			strlcpy(host,"?",sizeof(host));
		snprintf(service,sizeof(service),"%u",port);
	}
	if(!port)strlcpy(service,"*",sizeof(service));
	snprintf(buffer,size,"%s:%s",host,service);
}

static bool netstat_show_record(
	const netstat_record*record,bool tcp,const netstat_options*options
){
	bool listening=tcp?record->state==TCP_LISTEN:
		(!memcmp(record->remote_address,(uint8_t[16]){0},16)&&
		 !record->remote_port);
	if(options->all)return true;
	if(options->listening)return listening;
	return !listening;
}

static int netstat_protocol_file(
	const char*path,const char*protocol,bool tcp,sa_family_t family,
	const netstat_options*options
){
	char*data=netstat_read_all(path),*line,*next;
	int status=0;
	if(!data){
		if(errno==ENOENT)return 0;
		net_perror(path);
		return 1;
	}
	line=strchr(data,'\n');
	if(line)line++;
	while(line&&*line){
		netstat_record record={0};
		char local[NI_MAXHOST+NI_MAXSERV+2],remote[NI_MAXHOST+NI_MAXSERV+2];
		next=strchr(line,'\n');
		if(next)*next++=0;
		if(netstat_record_parse(line,&record,family)&&
		   netstat_show_record(&record,tcp,options)){
			char timer[48];
			netstat_endpoint_text(&record,true,protocol,options,
				local,sizeof(local));
			netstat_endpoint_text(&record,false,protocol,options,
				remote,sizeof(remote));
			printf("%-5s %6u %6u %-*s %-*s %-12s",
				protocol,record.receive_queue,record.transmit_queue,
				options->wide?46:23,local,options->wide?46:23,remote,
				tcp?netstat_tcp_state(record.state):
					(record.state==TCP_ESTABLISHED?"ESTABLISHED":""));
			if(options->extended)
				printf(" %-5u %llu",record.uid,
					(unsigned long long)record.inode);
			if(options->programs)printf(" %-16s","-");
			if(options->timers){
				netstat_timer_text(&record,timer,sizeof(timer));
				printf(" %-20s",timer);
			}
			putchar('\n');
		}
		line=next;
	}
	free(data);
	return status;
}

static int netstat_connections(const netstat_options*options){
	int width=options->wide?46:23,status=0;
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
	if(options->tcp){
		if(options->ipv4)status|=netstat_protocol_file(
			"/proc/net/tcp","tcp",true,AF_INET,options);
		if(options->ipv6)status|=netstat_protocol_file(
			"/proc/net/tcp6","tcp6",true,AF_INET6,options);
	}
	if(options->udp){
		if(options->ipv4)status|=netstat_protocol_file(
			"/proc/net/udp","udp",false,AF_INET,options);
		if(options->ipv6)status|=netstat_protocol_file(
			"/proc/net/udp6","udp6",false,AF_INET6,options);
	}
	return status;
}

static int netstat_interfaces(void){
	char*data=netstat_read_all("/proc/net/dev"),*line,*next;
	unsigned lines=0;
	if(!data){net_perror("/proc/net/dev");return 1;}
	puts("Iface             RX-OK RX-ERR RX-DRP      RX-B      TX-OK TX-ERR TX-DRP      TX-B");
	for(line=data;line&&*line;line=next){
		char*words[20],*name,*colon;
		size_t count;
		next=strchr(line,'\n');
		if(next)*next++=0;
		if(lines++<2)continue;
		colon=strchr(line,':');
		if(!colon)continue;
		*colon++=0,name=line;
		while(*name&&isspace((unsigned char)*name))name++;
		count=netstat_words(colon,words,ARRAYLEN(words));
		if(count<16)continue;
		printf("%-12s %10s %6s %6s %9s %10s %6s %6s %9s\n",
			name,words[1],words[2],words[3],words[0],
			words[9],words[10],words[11],words[8]);
	}
	free(data);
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
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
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
				state.protocol_selected=state.tcp=true;
				break;
			case 'u':
				if(!state.protocol_selected)state.tcp=state.udp=false;
				state.protocol_selected=state.udp=true;
				break;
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
	if(state.interfaces){
		do{
			status=netstat_interfaces();
			if(state.continuous)sleep(1);
		}while(state.continuous);
		return status;
	}
	do{
		status=netstat_connections(&state);
		if(state.continuous)sleep(1);
	}while(state.continuous);
	return status;
}
