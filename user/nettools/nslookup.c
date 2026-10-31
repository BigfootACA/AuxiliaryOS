/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<netdb.h>
#include<net/if.h>
#include<resolv.h>

static void nslookup_help(void){
	puts("Usage: nslookup [OPTION...] HOST [SERVER]\n\n"
	     "Query DNS for HOST. Names request A and AAAA records by default; a\n"
	     "numeric IPv4 or IPv6 HOST requests its PTR name. SERVER may be an IPv4\n"
	     "or IPv6 address or a resolvable host name.\n\n"
	     "  -type=TYPE, --type=TYPE        query TYPE\n"
	     "  -querytype=TYPE, --querytype=TYPE\n"
	     "                                 alias for --type\n"
	     "  -debug, --debug                print DNS packet details\n"
	     "  -port=PORT, --port=PORT        use server PORT (default 53)\n"
	     "  -h, --help                     display this help and exit\n\n"
	     "TYPE is soa, ns, a, aaaa, cname, mx, txt, ptr, srv, or any. Options\n"
	     "may appear before or after operands; -- ends option parsing.\n\n"
	     "Exit status is 0 when an answer is found, 1 when lookup fails, and 2\n"
	     "for invalid arguments or a local setup error.");
}

typedef struct nslookup_type{
	const char*name;
	uint16_t value;
}nslookup_type;

static const nslookup_type nslookup_types[]={
	{"soa",T_SOA},{"ns",T_NS},{"a",T_A},{"aaaa",T_AAAA},
	{"cname",T_CNAME},{"mx",T_MX},{"txt",T_TXT},{"ptr",T_PTR},
	{"srv",T_SRV},{"any",T_ANY},
};

static uint16_t nslookup_u16(const unsigned char*at){
	return (uint16_t)(((uint16_t)at[0]<<8)|at[1]);
}

static uint32_t nslookup_u32(const unsigned char*at){
	return ((uint32_t)at[0]<<24)|((uint32_t)at[1]<<16)|
		((uint32_t)at[2]<<8)|at[3];
}

static int nslookup_parse_type(const char*text,uint16_t*type){
	for(size_t index=0;index<NET_ARRAY_SIZE(nslookup_types);index++)
		if(!strcasecmp(text,nslookup_types[index].name)){
			*type=nslookup_types[index].value;
			return 0;
		}
	errno=EINVAL;
	return -1;
}

static const char*nslookup_type_name(uint16_t type){
	for(size_t index=0;index<NET_ARRAY_SIZE(nslookup_types);index++)
		if(nslookup_types[index].value==type)return nslookup_types[index].name;
	return "unknown";
}

static int nslookup_expand(
	const unsigned char*packet,const unsigned char*end,
	const unsigned char*at,char*name,size_t capacity
){
	return dn_expand(packet,end,at,name,(int)MIN(capacity,(size_t)INT_MAX));
}

static bool nslookup_print_txt(const unsigned char*at,size_t length){
	size_t offset=0;
	if(!length)return false;
	while(offset<length){
		size_t part=at[offset++];
		if(part>length-offset)return false;
		offset+=part;
	}
	offset=0;
	putchar('"');
	while(offset<length){
		size_t part=at[offset++];
		for(size_t index=0;index<part;index++){
			unsigned value=at[offset+index];
			if(value=='"'||value=='\\')putchar('\\');
			if(value>=0x20&&value<0x7f)putchar((int)value);
			else printf("\\%03u",value);
		}
		offset+=part;
	}
	putchar('"');
	return true;
}

static int nslookup_print_packet(
	const unsigned char*packet,size_t length,uint16_t query_type,bool debug
){
	const unsigned char*end=packet+length,*at;
	unsigned questions,answers,authority,additional,printed=0;
	if(length<12){errno=EPROTO;return -1;}
	questions=nslookup_u16(packet+4),answers=nslookup_u16(packet+6);
	authority=nslookup_u16(packet+8),additional=nslookup_u16(packet+10);
	if(debug)printf(";; id: %u, flags: 0x%04x; QUERY: %u, ANSWER: %u, "
		"AUTHORITY: %u, ADDITIONAL: %u\n",
		nslookup_u16(packet),nslookup_u16(packet+2),questions,answers,
		authority,additional);
	at=packet+12;
	for(unsigned index=0;index<questions;index++){
		char name[NS_MAXDNAME];
		int consumed=nslookup_expand(packet,end,at,name,sizeof(name));
		if(consumed<0||(size_t)(end-at)<(size_t)consumed+4)return -1;
		at+=(size_t)consumed;
		if(debug)printf(";; QUESTION: %s, type = %s, class = %u\n",name,
			nslookup_type_name(nslookup_u16(at)),nslookup_u16(at+2));
		at+=4;
	}
	if(!(nslookup_u16(packet+2)&0x0400U))puts("Non-authoritative answer:");
	else if(debug)puts("Authoritative answer:");
	for(unsigned section=0;section<3;section++){
		unsigned count=section==0?answers:section==1?authority:additional;
		if(debug)printf(";; %s RECORDS:\n",section==0?"ANSWER":
			section==1?"AUTHORITY":"ADDITIONAL");
		for(unsigned index=0;index<count;index++){
			char owner[NS_MAXDNAME],first[NS_MAXDNAME],second[NS_MAXDNAME];
			const unsigned char*rdata;
			uint16_t type,class_,rdlength;
			uint32_t ttl;
			int consumed=nslookup_expand(packet,end,at,owner,sizeof(owner));
			if(consumed<0||(size_t)(end-at)<(size_t)consumed+10)return -1;
			at+=(size_t)consumed;
			type=nslookup_u16(at),class_=nslookup_u16(at+2);
			ttl=nslookup_u32(at+4),rdlength=nslookup_u16(at+8),at+=10;
			if((size_t)(end-at)<rdlength)return -1;
			rdata=at,at+=rdlength;
			if(class_!=C_IN)continue;
			if(section==0)printed++;
			switch(type){
			case T_A:
				if(rdlength!=4||!inet_ntop(AF_INET,rdata,first,sizeof(first)))
					return -1;
				printf("Name:\t%s\nAddress:\t%s\n",owner,first);
				break;
			case T_AAAA:
				if(rdlength!=16||!inet_ntop(AF_INET6,rdata,first,sizeof(first)))
					return -1;
				printf("Name:\t%s\nAddress:\t%s\n",owner,first);
				break;
			case T_NS:case T_CNAME:case T_PTR:
			{
				int name_size=nslookup_expand(
					packet,end,rdata,first,sizeof(first)
				);
				if(name_size<=0||(size_t)name_size>rdlength)return -1;
				printf("%s\t%s = %s\n",owner,type==T_NS?"nameserver":
					type==T_CNAME?"canonical name":"name",first);
				break;
			}
			case T_MX:
			{
				int name_size=rdlength>=3?nslookup_expand(
					packet,end,rdata+2,first,sizeof(first)
				):-1;
				if(name_size<=0||(size_t)name_size>rdlength-2)return -1;
				printf("%s\tmail exchanger = %u %s\n",owner,
					nslookup_u16(rdata),first);
				break;
			}
			case T_TXT:
				printf("%s\ttext = ",owner);
				if(!nslookup_print_txt(rdata,rdlength))return -1;
				putchar('\n');
				break;
			case T_SRV:
			{
				int name_size=rdlength>=7?nslookup_expand(
					packet,end,rdata+6,first,sizeof(first)
				):-1;
				if(name_size<=0||(size_t)name_size>rdlength-6)return -1;
				printf("%s\tservice = %u %u %u %s\n",owner,
					nslookup_u16(rdata),nslookup_u16(rdata+2),
					nslookup_u16(rdata+4),first);
				break;
			}
			case T_SOA:
			{
				int first_size,second_size;
				size_t numeric;
				if(rdlength<22)return -1;
				first_size=nslookup_expand(packet,end,rdata,first,sizeof(first));
				if(first_size<=0||(size_t)first_size>=rdlength)return -1;
				second_size=nslookup_expand(packet,end,rdata+first_size,
					second,sizeof(second));
				if(second_size<=0||
				   (size_t)second_size>rdlength-(size_t)first_size)return -1;
				numeric=(size_t)first_size+(size_t)second_size;
				if(numeric+20!=rdlength)return -1;
				printf("%s\n\torigin = %s\n\tmail addr = %s\n"
					"\tserial = %u\n\trefresh = %u\n\tretry = %u\n"
					"\texpire = %u\n\tminimum = %u\n",owner,first,second,
					nslookup_u32(rdata+numeric),nslookup_u32(rdata+numeric+4),
					nslookup_u32(rdata+numeric+8),nslookup_u32(rdata+numeric+12),
					nslookup_u32(rdata+numeric+16));
				break;
			}
			default:
				if(debug)printf("%s\ttype %u, %u bytes, ttl %u\n",
					owner,type,rdlength,ttl);
				break;
			}
		}
	}
	(void)query_type;
	return printed?(int)printed:0;
}

static void nslookup_set_port(struct sockaddr_storage *server,in_port_t port){
	if(server->ss_family==AF_INET)
		((struct sockaddr_in*)server)->sin_port=port;
	else if(server->ss_family==AF_INET6)
		((struct sockaddr_in6*)server)->sin6_port=port;
}

static int nslookup_numeric_server(
	const char *text,struct sockaddr_storage *server
){
	struct sockaddr_in *inet=(struct sockaddr_in*)server;
	struct sockaddr_in6 *inet6=(struct sockaddr_in6*)server;
	char address[INET6_ADDRSTRLEN+IFNAMSIZ+2],*scope,*end;
	unsigned long scope_id=0;
	memzero(server,sizeof(*server));
	inet->sin_family=AF_INET,inet->sin_port=htons(53);
	if(inet_pton(AF_INET,text,&inet->sin_addr)==1)return 1;
	if(strlen(text)>=sizeof(address))return 0;
	strcpy(address,text);
	scope=strrchr(address,'%');
	if(scope){
		*scope++=0;
		if(!*scope)return 0;
		errno=0;
		scope_id=strtoul(scope,&end,10);
		if(errno||*end){
			scope_id=if_nametoindex(scope);
			if(!scope_id)return 0;
		}
		if(scope_id>UINT32_MAX)return 0;
	}
	memzero(server,sizeof(*server));
	inet6->sin6_family=AF_INET6,inet6->sin6_port=htons(53);
	inet6->sin6_scope_id=(uint32_t)scope_id;
	return inet_pton(AF_INET6,address,&inet6->sin6_addr)==1;
}

static int nslookup_server(
	const char *text,struct sockaddr_storage *server
){
	struct addrinfo hints={
		.ai_family=AF_UNSPEC,.ai_socktype=SOCK_DGRAM,.ai_protocol=IPPROTO_UDP,
	},*result=NULL;
	int error;
	if(nslookup_numeric_server(text,server))return 0;
	error=getaddrinfo(text,NULL,&hints,&result);
	if(error){net_error("%s: %s",text,gai_strerror(error));return -1;}
	if(result->ai_addrlen>sizeof(*server)){
		freeaddrinfo(result);net_error("%s: invalid address",text);return -1;
	}
	memzero(server,sizeof(*server));
	memcpy(server,result->ai_addr,result->ai_addrlen);
	nslookup_set_port(server,htons(53));
	freeaddrinfo(result);
	return 0;
}

static const char *nslookup_error(void){
	switch(h_errno){
	case HOST_NOT_FOUND:return "NXDOMAIN";
	case TRY_AGAIN:return "temporary failure";
	case NO_DATA:return "no answer";
	default:return "query failed";
	}
}

static void nslookup_print_server(
	const char *label,const struct sockaddr_storage *server
){
	char address[INET6_ADDRSTRLEN];
	const void *binary;
	in_port_t port;
	uint32_t scope_id=0;
	if(server->ss_family==AF_INET){
		const struct sockaddr_in *inet=(const struct sockaddr_in*)server;
		binary=&inet->sin_addr,port=inet->sin_port;
	}else{
		const struct sockaddr_in6 *inet6=(const struct sockaddr_in6*)server;
		binary=&inet6->sin6_addr,port=inet6->sin6_port;
		scope_id=inet6->sin6_scope_id;
	}
	if(!inet_ntop(server->ss_family,binary,address,sizeof(address)))
		strlcpy(address,"unknown",sizeof(address));
	printf("Server:\t\t%s\n",label?label:address);
	if(scope_id)printf("Address:\t%s%%%u#%u\n\n",
		address,scope_id,ntohs(port));
	else printf("Address:\t%s#%u\n\n",address,ntohs(port));
}

static int nslookup_address(
	const char *name,const char *server_label,
	const struct sockaddr_storage *server,
	int explicit_server
){
	struct resolv_answer *answer=malloc(sizeof(*answer));
	struct resolv_answer *answer6=malloc(sizeof(*answer6));
	struct sockaddr_storage selected=*server;
	int result,result6;
	if(!answer||!answer6){
		free(answer),free(answer6);net_error("out of memory");return 2;
	}
	result=resolv_lookup_a_ex(
		name,explicit_server?server:NULL,answer
	);
	if(explicit_server&&!result)selected=answer->server_address;
	result6=resolv_lookup_aaaa_ex(
		name,explicit_server?server:NULL,answer6
	);
	if(explicit_server&&result&&!result6)selected=answer6->server_address;
	nslookup_print_server(server_label,&selected);
	if(result<0&&result6<0){
		net_error("server can't find %s: %s",name,nslookup_error());
		free(answer),free(answer6);
		return 1;
	}
	puts((result<0||answer->authoritative)&&
	     (result6<0||answer6->authoritative)?
		"Authoritative answer:":"Non-authoritative answer:");
	struct resolv_answer *cname_answer=
		!result&&answer->cname_count?answer:answer6;
	for(size_t index=0;index<cname_answer->cname_count;index++)
		printf("%s\tcanonical name = %s\n",
			cname_answer->cnames[index].owner,
			cname_answer->cnames[index].target);
	if(!result)for(size_t index=0;index<answer->address_count;index++){
		char address[INET_ADDRSTRLEN];
		inet_ntop(AF_INET,&answer->addresses[index],address,sizeof(address));
		printf("Name:\t%s\nAddress:\t%s\n",
			answer->canonical_name,address);
	}
	if(!result6)for(size_t index=0;index<answer6->address6_count;index++){
		char address[INET6_ADDRSTRLEN];
		inet_ntop(AF_INET6,&answer6->addresses6[index],address,sizeof(address));
		printf("Name:\t%s\nAddress:\t%s\n",
			answer6->canonical_name,address);
	}
	free(answer),free(answer6);
	return 0;
}

static int nslookup_reverse(
	const char *name,int family,const void *address,const char *server_label,
	const struct sockaddr_storage *server,int explicit_server
){
	struct sockaddr_storage selected=*server;
	char host[NI_MAXHOST];
	int result=resolv_lookup_ptr_ex(family,address,
		explicit_server?server:NULL,
		host,sizeof(host),&selected);
	nslookup_print_server(server_label,&selected);
	if(result<0){
		net_error("server can't find %s: %s",name,nslookup_error());
		return 1;
	}
	printf("Name:\t%s\nAddress:\t%s\n",host,name);
	return 0;
}

static int nslookup_reverse_name(
	const char*name,char*reverse,size_t capacity
){
	struct in_addr address4;
	struct in6_addr address6;
	if(inet_pton(AF_INET,name,&address4)==1){
		const unsigned char*bytes=(const unsigned char*)&address4;
		int length=snprintf(reverse,capacity,"%u.%u.%u.%u.in-addr.arpa",
			bytes[3],bytes[2],bytes[1],bytes[0]);
		return length>=0&&(size_t)length<capacity?AF_INET:-1;
	}
	if(inet_pton(AF_INET6,name,&address6)==1){
		static const char hex[]="0123456789abcdef";
		size_t used=0;
		for(int index=15;index>=0;index--){
			unsigned value=address6.s6_addr[index];
			if(used+4>=capacity)return -1;
			reverse[used++]=hex[value&15],reverse[used++]='.';
			reverse[used++]=hex[value>>4],reverse[used++]='.';
		}
		if(used+9>=capacity)return -1;
		memcpy(reverse+used,"ip6.arpa",9);
		return AF_INET6;
	}
	return 0;
}

static int nslookup_typed_query(
	const char*name,uint16_t type,const char*server_label,
	const struct sockaddr_storage*server,int explicit_server,bool debug
){
	unsigned char*packet=malloc(65535);
	char reverse[80];
	const char*query=name;
	int reverse_family,length,printed;
	if(!packet){net_perror("malloc");return 2;}
	reverse_family=nslookup_reverse_name(name,reverse,sizeof(reverse));
	if(reverse_family<0){free(packet);net_error("invalid reverse address");return 2;}
	if(type==T_PTR&&reverse_family)query=reverse;
	length=explicit_server?
		res_query_server_ex(query,C_IN,type,packet,65535,server):
		res_query(query,C_IN,type,packet,65535);
	nslookup_print_server(server_label,server);
	if(length<0){
		net_error("server can't find %s: %s",name,nslookup_error());
		free(packet);
		return 1;
	}
	printed=nslookup_print_packet(packet,(size_t)length,type,debug);
	free(packet);
	if(printed<0){net_error("malformed DNS reply");return 1;}
	return printed?0:1;
}

int nslookup_main(int argc,char **argv){
	enum{NSLOOKUP_OPT_TYPE=256,NSLOOKUP_OPT_DEBUG,NSLOOKUP_OPT_PORT};
	static const struct option options[]={
		{"type",required_argument,NULL,NSLOOKUP_OPT_TYPE},
		{"querytype",required_argument,NULL,NSLOOKUP_OPT_TYPE},
		{"debug",no_argument,NULL,NSLOOKUP_OPT_DEBUG},
		{"port",required_argument,NULL,NSLOOKUP_OPT_PORT},
		{"help",no_argument,NULL,'h'},{NULL,0,NULL,0},
	};
	const char *name,*server_text=NULL,*server_label;
	struct sockaddr_storage server;
	struct in_addr numeric4;
	struct in6_addr numeric6;
	uint16_t query_types[NET_ARRAY_SIZE(nslookup_types)];
	uint32_t port=53;
	size_t query_count=0;
	bool debug=false,port_set=false;
	int option,explicit_server=0,status=0;
	net_reset_getopt();
	while((option=getopt_long_only(argc,argv,"h",options,NULL))!=-1){
		switch(option){
		case NSLOOKUP_OPT_TYPE:
			if(query_count>=NET_ARRAY_SIZE(query_types)||
			   nslookup_parse_type(optarg,&query_types[query_count])<0){
				net_error("invalid query type '%s'",optarg);return 2;
			}
			query_count++;
			break;
		case NSLOOKUP_OPT_DEBUG:debug=true;break;
		case NSLOOKUP_OPT_PORT:
			if(!net_parse_u32(optarg,&port,10)||!port||port>UINT16_MAX){
				net_error("invalid port '%s'",optarg);return 2;
			}
			port_set=true;
			break;
		case 'h':nslookup_help();return 0;
		default:nslookup_help();return 2;
		}
	}
	if(optind>=argc){net_error("missing HOST operand");nslookup_help();return 2;}
	name=argv[optind++];
	if(optind<argc)server_text=argv[optind++];
	if(optind<argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
	if(server_text){
		if(nslookup_server(server_text,&server)<0)return 2;
		explicit_server=1;
		server_label=server_text;
	}else{
		if(resolv_get_nameservers_ex(&server,1)<1){
			net_perror("resolver");return 2;
		}
		server_label=NULL;
	}
	nslookup_set_port(&server,htons((uint16_t)port));
	if(port_set)explicit_server=1;
	if(debug&&!query_count){
		if(inet_pton(AF_INET,name,&numeric4)==1||
		   inet_pton(AF_INET6,name,&numeric6)==1)
			query_types[query_count++]=T_PTR;
		else{
			query_types[query_count++]=T_A;
			query_types[query_count++]=T_AAAA;
		}
	}
	if(query_count){
		for(size_t index=0;index<query_count;index++)
			if(nslookup_typed_query(name,query_types[index],server_label,
				&server,explicit_server,debug))status=1;
		return status;
	}
	if(inet_pton(AF_INET,name,&numeric4)==1)
		return nslookup_reverse(
			name,AF_INET,&numeric4,server_label,&server,explicit_server
		);
	if(inet_pton(AF_INET6,name,&numeric6)==1)
		return nslookup_reverse(
			name,AF_INET6,&numeric6,server_label,&server,explicit_server
		);
	return nslookup_address(name,server_label,&server,explicit_server);
}
