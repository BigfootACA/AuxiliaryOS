/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nc_scan_common.h"
#include<poll.h>

#define PSCAN_DEFAULT_JOBS 32U
#define PSCAN_MAX_JOBS 60U

enum pscan_result{
	PSCAN_PENDING,
	PSCAN_OPEN,
	PSCAN_CLOSED,
	PSCAN_BLOCKED,
};

typedef struct pscan_slot{
	int fd;
	uint16_t port;
	uint64_t started;
	uint64_t deadline;
}pscan_slot;

static void pscan_help(void){
	puts("Usage: pscan [OPTIONS] HOST\n\n"
	     "Scan a range of TCP ports concurrently.\n\n"
	     "  -4, --ipv4            use IPv4 only\n"
	     "  -6, --ipv6            use IPv6 only\n"
	     "  -c, --closed          show closed ports too\n"
	     "  -b, --blocked         show timed out or blocked ports too\n"
	     "  -p, --min-port PORT   first port to scan (default 1)\n"
	     "  -P, --max-port PORT   last port to scan (default 1024)\n"
	     "  -t, --timeout MS      maximum probe timeout (default 5000)\n"
	     "  -T, --min-rtt MS      minimum adaptive timeout (default 5)\n"
	     "  -j, --jobs N          concurrent probes (default 32, maximum 60)\n"
	     "  -h, --help            display this help and exit\n\n"
	     "Options may appear before or after HOST. -- ends option parsing.");
}

static int pscan_parse_range(
	const char *text,uint32_t minimum,uint32_t maximum,uint32_t *value
){
	if(!net_parse_u32(text,value,10)||*value<minimum||*value>maximum){
		errno=EINVAL;
		return -1;
	}
	return 0;
}

static enum pscan_result pscan_error_result(int error){
	return error==ECONNREFUSED?PSCAN_CLOSED:
		error==0?PSCAN_OPEN:PSCAN_BLOCKED;
}

static void pscan_finish(
	pscan_slot *slot,enum pscan_result result,uint8_t *results,
	uint16_t first,unsigned *active,unsigned *open_ports,
	unsigned *closed_ports,uint64_t *window,uint64_t minimum,uint64_t maximum
){
	uint64_t elapsed=net_target_now_ms()-slot->started,candidate;
	results[slot->port-first]=(uint8_t)result;
	if(result==PSCAN_OPEN)(*open_ports)++;
	else if(result==PSCAN_CLOSED)(*closed_ports)++;
	if(result!=PSCAN_BLOCKED){
		candidate=(elapsed?:1)*4;
		if(candidate<minimum)candidate=minimum;
		if(candidate>maximum)candidate=maximum;
		*window=candidate;
	}
	close(slot->fd);
	slot->fd=-1;
	(*active)--;
}

int pscan_main(int argc,char **argv){
	static const struct option long_options[]={
		{"ipv4",no_argument,NULL,'4'},
		{"ipv6",no_argument,NULL,'6'},
		{"closed",no_argument,NULL,'c'},
		{"blocked",no_argument,NULL,'b'},
		{"min-port",required_argument,NULL,'p'},
		{"max-port",required_argument,NULL,'P'},
		{"timeout",required_argument,NULL,'t'},
		{"min-rtt",required_argument,NULL,'T'},
		{"jobs",required_argument,NULL,'j'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	uint32_t first_value=1,last_value=1024,timeout_value=5000,min_rtt_value=5;
	uint32_t jobs_value=PSCAN_DEFAULT_JOBS;
	struct sockaddr_storage address={0};
	socklen_t address_length=0;
	uint16_t first,last;
	uint32_t next;
	uint64_t window;
	unsigned active=0,open_ports=0,closed_ports=0;
	bool show_closed=false,show_blocked=false;
	pscan_slot *slots=NULL;
	struct pollfd *pollfds=NULL;
	uint8_t *results=NULL;
	const char *host;
	size_t count;
	int option,status=0,family=AF_UNSPEC;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"46cbp:P:t:T:j:h",long_options,NULL))!=-1){
		switch(option){
		case '4':
			if(family==AF_INET6){net_error("-4 and -6 are mutually exclusive");return 2;}
			family=AF_INET;break;
		case '6':
			if(family==AF_INET){net_error("-4 and -6 are mutually exclusive");return 2;}
			family=AF_INET6;break;
		case 'c':show_closed=true;break;
		case 'b':show_blocked=true;break;
		case 'p':
			if(pscan_parse_range(optarg,1,UINT16_MAX,&first_value)<0){
				net_error("%s: invalid minimum port",optarg);return 2;
			}
			break;
		case 'P':
			if(pscan_parse_range(optarg,1,UINT16_MAX,&last_value)<0){
				net_error("%s: invalid maximum port",optarg);return 2;
			}
			break;
		case 't':
			if(pscan_parse_range(optarg,1,INT_MAX,&timeout_value)<0){
				net_error("%s: invalid timeout",optarg);return 2;
			}
			break;
		case 'T':
			if(pscan_parse_range(optarg,1,INT_MAX,&min_rtt_value)<0){
				net_error("%s: invalid minimum RTT",optarg);return 2;
			}
			break;
		case 'j':
			if(pscan_parse_range(optarg,1,PSCAN_MAX_JOBS,&jobs_value)<0){
				net_error("%s: invalid job count",optarg);return 2;
			}
			break;
		case 'h':pscan_help();return 0;
		default:pscan_help();return 2;
		}
	}
	if(argc-optind!=1){pscan_help();return 2;}
	if(first_value>last_value){net_error("minimum port exceeds maximum port");return 2;}
	if(min_rtt_value>timeout_value){net_error("minimum RTT exceeds timeout");return 2;}
	host=argv[optind];
	{
		struct addrinfo hints={.ai_family=family,.ai_socktype=SOCK_STREAM,
			.ai_protocol=IPPROTO_TCP},*results=NULL;
		int error=getaddrinfo(host,NULL,&hints,&results);
		if(error||!results||results->ai_addrlen>sizeof(address)){
			if(results)freeaddrinfo(results);
			net_error("cannot resolve '%s': %s",host,gai_strerror(error));
			return 2;
		}
		memcpy(&address,results->ai_addr,results->ai_addrlen);
		address_length=results->ai_addrlen;
		freeaddrinfo(results);
	}
	first=(uint16_t)first_value,last=(uint16_t)last_value,next=first;
	count=(size_t)last-(size_t)first+1;
	if(jobs_value>count)jobs_value=(uint32_t)count;
	results=calloc(count,sizeof(*results));
	slots=calloc(jobs_value,sizeof(*slots));
	pollfds=calloc(jobs_value,sizeof(*pollfds));
	if(!results||!slots||!pollfds){net_perror("calloc");status=2;goto done;}
	for(uint32_t i=0;i<jobs_value;i++)slots[i].fd=-1;
	window=timeout_value;
	printf("Scanning %s ports %u to %u\n Port\tProto\tState\tService\n",
		host,(unsigned)first,(unsigned)last);
	while(next<=last||active){
		for(uint32_t i=0;i<jobs_value&&next<=last;i++){
			struct sockaddr_storage remote=address;
			int error,fd;
			uint64_t now;
			if(slots[i].fd>=0)continue;
			if(remote.ss_family==AF_INET)
				((struct sockaddr_in*)&remote)->sin_port=htons((uint16_t)next);
			else ((struct sockaddr_in6*)&remote)->sin6_port=htons((uint16_t)next);
			fd=socket(remote.ss_family,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
			if(fd<0){net_perror("socket");status=2;goto done;}
			now=net_target_now_ms();
			slots[i]=(pscan_slot){
				.fd=fd,.port=(uint16_t)next,.started=now,.deadline=now+window,
			};
			next++,active++;
			if(connect(fd,(const struct sockaddr*)&remote,address_length)==0){
				pscan_finish(&slots[i],PSCAN_OPEN,results,first,&active,
					&open_ports,&closed_ports,&window,min_rtt_value,timeout_value);
				continue;
			}
			error=errno;
			if(error!=EINPROGRESS&&error!=EALREADY&&error!=EAGAIN)
				pscan_finish(&slots[i],pscan_error_result(error),results,first,
					&active,&open_ports,&closed_ports,&window,
					min_rtt_value,timeout_value);
		}
		if(!active)continue;
		{
			uint64_t now=net_target_now_ms(),deadline=UINT64_MAX;
			int ready_count;
			for(uint32_t i=0;i<jobs_value;i++){
				pollfds[i]=(struct pollfd){.fd=slots[i].fd,.events=POLLOUT};
				if(slots[i].fd>=0&&slots[i].deadline<deadline)
					deadline=slots[i].deadline;
			}
			ready_count=poll(pollfds,jobs_value,net_target_timeout(now,deadline));
			if(ready_count<0){
				if(errno==EINTR)continue;
				net_perror("poll");status=2;goto done;
			}
			now=net_target_now_ms();
			for(uint32_t i=0;i<jobs_value;i++){
				int error=0;
				socklen_t length=sizeof(error);
				if(slots[i].fd<0)continue;
				if(pollfds[i].revents&(POLLOUT|POLLERR|POLLHUP)){
					if(getsockopt(slots[i].fd,SOL_SOCKET,SO_ERROR,&error,&length)<0)
						error=errno;
					pscan_finish(&slots[i],pscan_error_result(error),results,first,
						&active,&open_ports,&closed_ports,&window,
						min_rtt_value,timeout_value);
				}else if(now>=slots[i].deadline)
					pscan_finish(&slots[i],PSCAN_BLOCKED,results,first,&active,
						&open_ports,&closed_ports,&window,
						min_rtt_value,timeout_value);
			}
		}
	}
	for(size_t i=0;i<count;i++){
		enum pscan_result result=(enum pscan_result)results[i];
		uint16_t port=(uint16_t)(first+i);
		const char *state=result==PSCAN_OPEN?"open":
			result==PSCAN_CLOSED?"closed":"blocked";
		if(result==PSCAN_OPEN||(result==PSCAN_CLOSED&&show_closed)||
		   (result==PSCAN_BLOCKED&&show_blocked))
			printf("%5u\ttcp\t%s\t%s\n",(unsigned)port,state,
				net_target_service_name(port));
	}
	printf("%u closed, %u open, %zu timed out (or blocked) ports\n",
		closed_ports,open_ports,count-closed_ports-open_ports);
	done:
	if(slots)for(uint32_t i=0;i<jobs_value;i++)if(slots[i].fd>=0)close(slots[i].fd);
	free(pollfds);free(slots);free(results);
	return status;
}
