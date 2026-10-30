/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nc_scan_common.h"
#include<poll.h>
#include<signal.h>
#include<sys/wait.h>

#define NC_BUFFER_SIZE 8192

typedef struct nc_options{
	const char *source_text;
	const char *source_port_text;
	const char *exec_path;
	const char *file_path;
	uint16_t source_port;
	uint64_t wait_ms;
	uint64_t interval_ms;
	unsigned verbose;
	unsigned listen_count;
	int family;
	bool have_source_port;
	bool have_wait;
	bool listen;
	bool numeric;
	bool udp;
	bool zero_io;
}nc_options;

typedef struct nc_buffer{
	uint8_t data[NC_BUFFER_SIZE];
	size_t offset;
	size_t length;
}nc_buffer;

static void nc_help(void){
	puts("Usage: nc [OPTIONS] HOST PORT\n"
	     "       nc [OPTIONS] -l -p PORT [HOST [PORT]]\n\n"
	     "       nc [OPTIONS] -f FILE\n\n"
	     "Open a TCP or UDP connection, or FILE, and copy data between it and\n"
	     "standard input and output. netcat is an alias for nc.\n\n"
	     "  -4, --ipv4            use IPv4 only\n"
	     "  -6, --ipv6            use IPv6 only\n"
	     "  -e, --exec PROG       run PROG after connecting\n"
	     "  -f, --file FILE       use FILE instead of a network connection\n"
	     "  -l, --listen          listen for an incoming connection; use -ll with\n"
	     "                         --exec for a persistent TCP server\n"
	     "  -p, --local-port PORT bind the local port\n"
	     "  -s, --source ADDR     bind the local address\n"
	     "  -w, --wait SEC        connection and final-read timeout\n"
	     "  -i, --interval SEC    delay between lines sent\n"
	     "  -n, --numeric         require numeric addresses and ports\n"
	     "  -u, --udp             use UDP instead of TCP\n"
	     "  -v, --verbose         report connection details\n"
	     "  -z, --zero            connect without transferring data\n"
	     "  -h, --help            display this help and exit\n\n"
	     "Options may appear before or after operands. -- ends option parsing.");
}

static socklen_t nc_address_length(const struct sockaddr_storage*address){
	if(address->ss_family==AF_INET)return sizeof(struct sockaddr_in);
	if(address->ss_family==AF_INET6)return sizeof(struct sockaddr_in6);
	return 0;
}

static void nc_address_set_port(struct sockaddr_storage*address,uint16_t port){
	if(address->ss_family==AF_INET)
		((struct sockaddr_in*)address)->sin_port=htons(port);
	else if(address->ss_family==AF_INET6)
		((struct sockaddr_in6*)address)->sin6_port=htons(port);
}

static uint16_t nc_address_port(const struct sockaddr_storage*address){
	if(address->ss_family==AF_INET)
		return ntohs(((const struct sockaddr_in*)address)->sin_port);
	if(address->ss_family==AF_INET6)
		return ntohs(((const struct sockaddr_in6*)address)->sin6_port);
	return 0;
}

static int nc_resolve_one(
	const char*host,int family,bool numeric,bool passive,uint16_t port,
	bool udp,struct sockaddr_storage*address,socklen_t*length
){
	struct addrinfo hints={
		.ai_flags=(numeric?AI_NUMERICHOST:0)|(passive?AI_PASSIVE:0),
		.ai_family=family,.ai_socktype=udp?SOCK_DGRAM:SOCK_STREAM,
		.ai_protocol=udp?IPPROTO_UDP:IPPROTO_TCP,
	},*results=NULL;
	char service[8];
	int error;
	snprintf(service,sizeof(service),"%u",(unsigned)port);
	error=getaddrinfo(host,service,&hints,&results);
	if(error||!results||results->ai_addrlen>sizeof(*address)){
		if(results)freeaddrinfo(results);
		net_target_resolver_errno(error);
		return -1;
	}
	memzero(address,sizeof(*address));
	memcpy(address,results->ai_addr,results->ai_addrlen);
	*length=results->ai_addrlen;
	freeaddrinfo(results);
	return 0;
}

static int nc_parse_seconds(const char *text,uint64_t *milliseconds){
	const char *at=text;
	uint64_t whole=0,fraction=0,scale=1,result;
	bool dot=false,digit=false;
	if(!text||!*text||*text=='-')goto invalid;
	while(*at){
		if(*at=='.'){
			if(dot)goto invalid;
			dot=true,at++;
			continue;
		}
		if(*at<'0'||*at>'9')goto invalid;
		digit=true;
		if(!dot){
			if(whole>((uint64_t)INT_MAX/1000ULL)/10ULL)goto invalid;
			whole=whole*10ULL+(uint64_t)(*at-'0');
		}else if(scale<1000){
			fraction=fraction*10ULL+(uint64_t)(*at-'0');
			scale*=10ULL;
		}
		at++;
	}
	if(!digit||whole>(uint64_t)INT_MAX/1000ULL)goto invalid;
	result=whole*1000ULL;
	if(scale>1)result+=(fraction*1000ULL+scale-1)/scale;
	if(result>(uint64_t)INT_MAX)goto invalid;
	*milliseconds=result;
	return 0;
	invalid:
	errno=EINVAL;
	return -1;
}

static int nc_socket_error(int fd){
	int error=0;
	socklen_t length=sizeof(error);
	if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&length)<0)return errno;
	return error;
}

static int nc_wait_fd(int fd,short events,bool finite,uint64_t deadline){
	struct pollfd ready={.fd=fd,.events=events};
	for(;;){
		int timeout=finite?net_target_timeout(net_target_now_ms(),deadline):-1;
		int result=poll(&ready,1,timeout);
		if(result>0)return ready.revents;
		if(result==0){errno=ETIMEDOUT;return -1;}
		if(errno!=EINTR)return -1;
	}
}

static int nc_bind_local(int fd,int family,const nc_options *options){
	struct sockaddr_storage local={0};
	socklen_t length;
	if(options->source_text&&nc_resolve_one(
		options->source_text,family,options->numeric,true,options->source_port,
		options->udp,&local,&length
	)<0){
		return -1;
	}
	if(!options->source_text&&!options->have_source_port)return 0;
	if(!options->source_text){
		if(family==AF_INET){
			struct sockaddr_in*inet=(struct sockaddr_in*)&local;
			inet->sin_family=AF_INET,length=sizeof(*inet);
		}else{
			struct sockaddr_in6*inet6=(struct sockaddr_in6*)&local;
			inet6->sin6_family=AF_INET6,length=sizeof(*inet6);
		}
		nc_address_set_port(&local,options->source_port);
	}
	if(bind(fd,(const struct sockaddr*)&local,length)<0){
		net_perror("bind");
		return -1;
	}
	return 0;
}

static int nc_connect_socket(
	const nc_options *options,const char*host,uint16_t port
){
	struct addrinfo hints={
		.ai_flags=options->numeric?AI_NUMERICHOST:0,
		.ai_family=options->family,.ai_socktype=options->udp?SOCK_DGRAM:SOCK_STREAM,
		.ai_protocol=options->udp?IPPROTO_UDP:IPPROTO_TCP,
	},*addresses=NULL;
	char service[8];
	int lookup,saved=EHOSTUNREACH;
	snprintf(service,sizeof(service),"%u",(unsigned)port);
	lookup=getaddrinfo(host,service,&hints,&addresses);
	if(lookup){net_target_resolver_errno(lookup);return -1;}
	for(struct addrinfo*at=addresses;at;at=at->ai_next){
		uint64_t deadline=net_target_now_ms()+options->wait_ms;
		int result,error,fd;
		if(at->ai_family!=AF_INET&&at->ai_family!=AF_INET6)continue;
		fd=socket(at->ai_family,
			(options->udp?SOCK_DGRAM:SOCK_STREAM)|SOCK_NONBLOCK,
			options->udp?IPPROTO_UDP:IPPROTO_TCP);
		if(fd<0){saved=errno;continue;}
		if(nc_bind_local(fd,at->ai_family,options)<0){saved=errno;close(fd);continue;}
		result=connect(fd,at->ai_addr,at->ai_addrlen);
		if(result==0){freeaddrinfo(addresses);return fd;}
		if(errno!=EINPROGRESS&&errno!=EALREADY&&errno!=EAGAIN){
			saved=errno;close(fd);continue;
		}
		result=nc_wait_fd(fd,POLLOUT,options->have_wait,deadline);
		if(result<0){saved=errno;close(fd);continue;}
		error=nc_socket_error(fd);
		if(error){saved=error;close(fd);continue;}
		freeaddrinfo(addresses);
		return fd;
	}
	freeaddrinfo(addresses);
	errno=saved;
	return -1;
}

static bool nc_peer_matches(
	const struct sockaddr_storage *peer,const struct sockaddr_storage*filter,
	bool have_address,bool have_port,uint16_t port
){
	if(have_address){
		if(peer->ss_family!=filter->ss_family)return false;
		if(peer->ss_family==AF_INET&&memcmp(
			&((const struct sockaddr_in*)peer)->sin_addr,
			&((const struct sockaddr_in*)filter)->sin_addr,
			sizeof(struct in_addr)))return false;
		if(peer->ss_family==AF_INET6){
			const struct sockaddr_in6*peer6=(const struct sockaddr_in6*)peer;
			const struct sockaddr_in6*filter6=(const struct sockaddr_in6*)filter;
			if(memcmp(&peer6->sin6_addr,&filter6->sin6_addr,
			   sizeof(struct in6_addr))||
			   (filter6->sin6_scope_id&&
			    peer6->sin6_scope_id!=filter6->sin6_scope_id))return false;
		}
	}
	return !have_port||nc_address_port(peer)==port;
}

static void nc_report_peer(const char *prefix,const struct sockaddr_storage *peer){
	char text[NI_MAXHOST],service[NI_MAXSERV];
	if(getnameinfo((const struct sockaddr*)peer,nc_address_length(peer),
		text,sizeof(text),service,sizeof(service),NI_NUMERICHOST|NI_NUMERICSERV))
		strlcpy(text,"?",sizeof(text)),strlcpy(service,"?",sizeof(service));
	net_error("%s %s %s",prefix,text,service);
}

static int nc_listen_socket(
	const nc_options *options,bool filter_address,
	const struct sockaddr_storage*peer_address,
	bool filter_port,uint16_t peer_port
){
	struct sockaddr_storage local={0};
	socklen_t local_length;
	int one=1,fd,family=options->family;
	uint64_t deadline=net_target_now_ms()+options->wait_ms;
	if(family==AF_UNSPEC)family=filter_address?peer_address->ss_family:AF_INET;
	if(options->source_text&&nc_resolve_one(
		options->source_text,family,options->numeric,true,options->source_port,
		options->udp,&local,&local_length
	)<0){
		net_error("cannot resolve source address '%s'",options->source_text);
		return -1;
	}
	if(!options->source_text){
		if(family==AF_INET){
			struct sockaddr_in*inet=(struct sockaddr_in*)&local;
			inet->sin_family=AF_INET,local_length=sizeof(*inet);
		}else{
			struct sockaddr_in6*inet6=(struct sockaddr_in6*)&local;
			inet6->sin6_family=AF_INET6,local_length=sizeof(*inet6);
		}
		nc_address_set_port(&local,options->source_port);
	}
	fd=socket(family,(options->udp?SOCK_DGRAM:SOCK_STREAM)|SOCK_NONBLOCK,
		options->udp?IPPROTO_UDP:IPPROTO_TCP);
	if(fd<0){net_perror("socket");return -1;}
	(void)setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
	if(bind(fd,(const struct sockaddr*)&local,local_length)<0){
		net_perror("bind");close(fd);return -1;
	}
	if(options->verbose){
		struct sockaddr_storage bound={0};
		socklen_t length=sizeof(bound);
		if(getsockname(fd,(struct sockaddr*)&bound,&length)==0)
			nc_report_peer("listening on",&bound);
	}
	if(options->udp){
		for(;;){
			struct sockaddr_storage peer={0};
			socklen_t length=sizeof(peer);
			uint8_t discard[256];
			int ready=nc_wait_fd(fd,POLLIN,options->have_wait,deadline);
			ssize_t received;
			if(ready<0){net_perror("listen");close(fd);return -1;}
			received=recvfrom(fd,discard,sizeof(discard),MSG_PEEK|MSG_DONTWAIT,
				(struct sockaddr*)&peer,&length);
			if(received<0){
				if(errno==EAGAIN||errno==EINTR)continue;
				net_perror("recvfrom");close(fd);return -1;
			}
			if(!nc_peer_matches(&peer,peer_address,filter_address,
				filter_port,peer_port)){
				(void)recvfrom(fd,discard,sizeof(discard),MSG_DONTWAIT,NULL,NULL);
				continue;
			}
			if(connect(fd,(const struct sockaddr*)&peer,length)<0){
				net_perror("connect");close(fd);return -1;
			}
			if(options->verbose)nc_report_peer("received from",&peer);
			return fd;
		}
	}
	if(listen(fd,4)<0){net_perror("listen");close(fd);return -1;}
	for(;;){
		struct sockaddr_storage peer={0};
		socklen_t length=sizeof(peer);
		int accepted,ready=nc_wait_fd(fd,POLLIN,options->have_wait,deadline);
		if(ready<0){net_perror("listen");close(fd);return -1;}
		accepted=accept4(fd,(struct sockaddr*)&peer,&length,SOCK_NONBLOCK);
		if(accepted<0){
			if(errno==EAGAIN||errno==EINTR)continue;
			net_perror("accept");close(fd);return -1;
		}
		if(!nc_peer_matches(&peer,peer_address,filter_address,
			filter_port,peer_port)){
			if(options->verbose)nc_report_peer("rejected",&peer);
			close(accepted);
			continue;
		}
		close(fd);
		if(options->verbose)nc_report_peer("connected from",&peer);
		return accepted;
	}
}

static int nc_exec_connected(int fd,const char *path){
	int notice[2],status=127,exec_error=0;
	ssize_t length;
	pid_t child,waited;
	if(pipe2(notice,O_CLOEXEC)<0){net_perror("pipe");return 1;}
	child=fork();
	if(child<0){net_perror("fork");close(notice[0]);close(notice[1]);return 1;}
	if(child==0){
		char *const arguments[]={(char*)path,NULL};
		close(notice[0]);
		if((fd!=STDIN_FILENO&&dup2(fd,STDIN_FILENO)<0)||
		   (fd!=STDOUT_FILENO&&dup2(fd,STDOUT_FILENO)<0)){
			exec_error=errno;
			(void)write(notice[1],&exec_error,sizeof(exec_error));
			exit(126);
		}
		if(fd>STDERR_FILENO)close(fd);
		execvp(path,arguments);
		exec_error=errno;
		(void)write(notice[1],&exec_error,sizeof(exec_error));
		exit(exec_error==ENOENT?127:126);
	}
	close(notice[1]);
	do length=read(notice[0],&exec_error,sizeof(exec_error));
	while(length<0&&errno==EINTR);
	close(notice[0]);
	if(length==(ssize_t)sizeof(exec_error)){
		errno=exec_error;
		net_perror(path);
	}
	do waited=waitpid(child,&status,0);while(waited<0&&errno==EINTR);
	if(waited<0){net_perror("waitpid");return 1;}
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return 1;
}

static int nc_spawn_exec(int fd,const char*path){
	pid_t child=fork();
	if(child<0){net_perror("fork");return -1;}
	if(child==0){
		char*const arguments[]={(char*)path,NULL};
		if((fd!=STDIN_FILENO&&dup2(fd,STDIN_FILENO)<0)||
		   (fd!=STDOUT_FILENO&&dup2(fd,STDOUT_FILENO)<0))exit(126);
		if(fd>STDERR_FILENO)close(fd);
		execvp(path,arguments);
		exit(errno==ENOENT?127:126);
	}
	return 0;
}

static size_t nc_line_length(const nc_buffer *buffer){
	const uint8_t *newline=memchr(
		buffer->data+buffer->offset,'\n',buffer->length
	);
	return newline?(size_t)(newline-(buffer->data+buffer->offset))+1:
		buffer->length;
}

static int nc_copy_data(int fd,bool udp,const nc_options *options){
	nc_buffer *buffers=calloc(2,sizeof(*buffers));
	nc_buffer *outgoing=buffers,*incoming=buffers?buffers+1:NULL;
	uint64_t send_after=0,final_deadline=0;
	bool stdin_eof=false,remote_eof=false,write_shutdown=false,final_started=false;
	int status=0;
	if(!buffers){net_perror("calloc");return 1;}
	(void)signal(SIGPIPE,SIG_IGN);
	for(;;){
		struct pollfd ready[3]={
			{.fd=fd,.events=0},{.fd=STDIN_FILENO,.events=0},
			{.fd=STDOUT_FILENO,.events=0},
		};
		uint64_t now=net_target_now_ms(),next_deadline=0;
		int timeout=-1,result;
		if(stdin_eof&&outgoing->length==0&&!write_shutdown){
			if(!udp)(void)shutdown(fd,SHUT_WR);
			write_shutdown=true;
			if(options->have_wait){
				final_started=true;
				final_deadline=now+options->wait_ms;
			}else if(udp)break;
		}
		/* Match netcat's normal EOF behaviour: once the peer has closed its
		 * sending half and everything already received reached stdout, there is
		 * no more useful relay work to wait for.  In particular, do not leave nc
		 * blocked on an interactive stdin after the remote side has exited. */
		if(remote_eof&&incoming->length==0)break;
		if(final_started&&now>=final_deadline){
			remote_eof=true;
			if(!incoming->length)break;
		}
		if(!remote_eof)ready[0].events|=POLLIN;
		if(outgoing->length&&now>=send_after)ready[0].events|=POLLOUT;
		if(!stdin_eof&&!outgoing->length)ready[1].events=POLLIN;
		if(incoming->length)ready[2].events=POLLOUT;
		if(outgoing->length&&send_after>now)next_deadline=send_after;
		if(final_started&&(!next_deadline||final_deadline<next_deadline))
			next_deadline=final_deadline;
		if(next_deadline)timeout=net_target_timeout(now,next_deadline);
		result=poll(ready,3,timeout);
		if(result<0){
			if(errno==EINTR)continue;
			net_perror("poll");status=1;break;
		}
		if(!result)continue;
		if(ready[0].revents&POLLNVAL){
			errno=EBADF;net_perror("socket");status=1;break;
		}
		if(incoming->length&&ready[2].revents&(POLLNVAL|POLLERR|POLLHUP)){
			errno=EBADF;net_perror("write");status=1;break;
		}
		if(ready[2].revents&POLLOUT){
			ssize_t wrote=write(STDOUT_FILENO,incoming->data+incoming->offset,
				incoming->length);
			if(wrote>0){
				incoming->offset+=(size_t)wrote;
				incoming->length-=(size_t)wrote;
				if(!incoming->length)incoming->offset=0;
			}else if(wrote<0&&errno!=EINTR&&errno!=EAGAIN){
				net_perror("write");status=1;break;
			}
		}
		if(!stdin_eof&&(ready[1].revents&POLLNVAL))stdin_eof=true;
		if(!stdin_eof&&ready[1].revents&(POLLIN|POLLHUP|POLLERR)){
			ssize_t got=read(STDIN_FILENO,outgoing->data,sizeof(outgoing->data));
			if(got>0)outgoing->offset=0,outgoing->length=(size_t)got;
			else if(!got)stdin_eof=true;
			else if(errno!=EINTR&&errno!=EAGAIN){
				net_perror("read");status=1;break;
			}
		}
		now=net_target_now_ms();
		if(outgoing->length&&now>=send_after&&
		   ready[0].revents&(POLLOUT|POLLERR|POLLHUP)){
			size_t line=nc_line_length(outgoing);
			ssize_t sent=send(fd,outgoing->data+outgoing->offset,line,
				MSG_DONTWAIT|MSG_NOSIGNAL);
			if(sent>0){
				bool completed_line=(size_t)sent==line&&
					outgoing->data[outgoing->offset+line-1]=='\n';
				outgoing->offset+=(size_t)sent;
				outgoing->length-=(size_t)sent;
				if(!outgoing->length)outgoing->offset=0;
				if(completed_line&&options->interval_ms)
					send_after=now+options->interval_ms;
			}else if(sent<0&&errno!=EINTR&&errno!=EAGAIN){
				if(options->verbose)net_perror("send");
				status=1;break;
			}
		}
		if(!remote_eof&&!incoming->length&&
		   ready[0].revents&(POLLIN|POLLERR|POLLHUP|POLLRDHUP)){
			ssize_t got=recv(fd,incoming->data,sizeof(incoming->data),MSG_DONTWAIT);
			if(got>0)incoming->offset=0,incoming->length=(size_t)got;
			else if(!got){
				if(!udp)remote_eof=true;
			}else if(errno!=EINTR&&errno!=EAGAIN){
				if(options->verbose)net_perror("recv");
				remote_eof=true,status=1;
			}else if(got<0&&
			         (ready[0].revents&(POLLERR|POLLHUP|POLLRDHUP))){
				int error=nc_socket_error(fd);
				if(error){
					errno=error;
					if(options->verbose)net_perror("recv");
					remote_eof=true,status=1;
				}else if(!udp&&ready[0].revents&(POLLHUP|POLLRDHUP))
					remote_eof=true;
			}
		}
	}
	free(buffers);
	return status;
}


int nc_main(int argc,char **argv){
	static const struct option long_options[]={
		{"ipv4",no_argument,NULL,'4'},
		{"ipv6",no_argument,NULL,'6'},
		{"exec",required_argument,NULL,'e'},
		{"file",required_argument,NULL,'f'},
		{"listen",no_argument,NULL,'l'},
		{"local-port",required_argument,NULL,'p'},
		{"source",required_argument,NULL,'s'},
		{"wait",required_argument,NULL,'w'},
		{"interval",required_argument,NULL,'i'},
		{"numeric",no_argument,NULL,'n'},
		{"udp",no_argument,NULL,'u'},
		{"verbose",no_argument,NULL,'v'},
		{"zero",no_argument,NULL,'z'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	nc_options options={.family=AF_UNSPEC};
	const char *host=NULL,*port_text=NULL;
	struct sockaddr_storage peer_address={0};
	socklen_t peer_length=0;
	uint16_t port=0;
	bool filter_address=false,filter_port=false;
	int option,fd,status;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"46e:f:lp:s:w:i:nuvzh",long_options,NULL))!=-1){
		switch(option){
		case '4':
			if(options.family==AF_INET6){net_error("-4 and -6 are mutually exclusive");return 2;}
			options.family=AF_INET;break;
		case '6':
			if(options.family==AF_INET){net_error("-4 and -6 are mutually exclusive");return 2;}
			options.family=AF_INET6;break;
		case 'e':options.exec_path=optarg;break;
		case 'f':options.file_path=optarg;break;
		case 'l':options.listen=true;options.listen_count++;break;
		case 'p':
			options.source_port_text=optarg;
			options.have_source_port=true;
			break;
		case 's':options.source_text=optarg;break;
		case 'w':
			if(nc_parse_seconds(optarg,&options.wait_ms)<0||!options.wait_ms){
				net_error("%s: invalid timeout",optarg);return 2;
			}
			options.have_wait=true;
			break;
		case 'i':
			if(nc_parse_seconds(optarg,&options.interval_ms)<0){
				net_error("%s: invalid interval",optarg);return 2;
			}
			break;
		case 'n':options.numeric=true;break;
		case 'u':options.udp=true;break;
		case 'v':options.verbose++;break;
		case 'z':options.zero_io=true;break;
		case 'h':nc_help();return 0;
		default:nc_help();return 2;
		}
	}
	if(options.file_path){
		if(options.listen||options.source_text||options.have_source_port||
		   options.udp||argc!=optind){
			net_error("--file cannot be combined with network operands or options");
			return 2;
		}
		fd=open(options.file_path,O_RDWR|O_NONBLOCK);
		if(fd<0){net_perror(options.file_path);return 1;}
		if(options.zero_io){close(fd);return 0;}
		status=options.exec_path?nc_exec_connected(fd,options.exec_path):
			nc_copy_data(fd,false,&options);
		close(fd);
		return status;
	}
	if(options.listen_count>1&&(!options.exec_path||options.udp)){
		net_error("persistent listen mode requires --exec and TCP");return 2;
	}
	if(options.have_source_port&&net_target_parse_port(
		options.source_port_text,options.numeric,options.udp,true,
		&options.source_port
	)<0){
		net_error("%s: invalid local port",options.source_port_text);
		return 2;
	}
	if(options.listen){
		int operands=argc-optind;
		if(!options.have_source_port){
			if(operands==1){
				port_text=argv[optind++];
				if(net_target_parse_port(port_text,options.numeric,options.udp,
					false,&options.source_port)<0){
					net_error("%s: invalid listen port",port_text);return 2;
				}
				options.have_source_port=true;
			}else{
				net_error("listen mode requires -p PORT");return 2;
			}
		}
		if(optind<argc){
			host=argv[optind++];
			filter_address=true;
		}
		if(optind<argc){
			port_text=argv[optind++];
			if(net_target_parse_port(port_text,options.numeric,options.udp,
				false,&port)<0){net_error("%s: invalid port",port_text);return 2;}
			filter_port=true;
		}
		if(optind<argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
		if(filter_address&&nc_resolve_one(host,options.family,options.numeric,
			false,filter_port?port:0,options.udp,&peer_address,&peer_length)<0){
			net_error("cannot resolve '%s'",host);return 2;
		}
		(void)peer_length;
		fd=nc_listen_socket(&options,filter_address,&peer_address,filter_port,port);
	}else{
		if(argc-optind!=2){nc_help();return 2;}
		host=argv[optind++],port_text=argv[optind++];
		if(net_target_parse_port(port_text,options.numeric,options.udp,false,&port)<0){
			net_error("%s: invalid port",port_text);return 2;
		}
		fd=nc_connect_socket(&options,host,port);
		if(fd<0)net_perror(host);
		if(fd>=0&&options.verbose)net_error("connected to %s %u",host,(unsigned)port);
	}
	if(fd<0)return 1;
	if(options.listen_count>1){
		for(;;){
			if(nc_spawn_exec(fd,options.exec_path)<0){close(fd);return 1;}
			close(fd);
			while(waitpid(-1,NULL,WNOHANG)>0);
			fd=nc_listen_socket(&options,filter_address,&peer_address,
				filter_port,port);
			if(fd<0)return errno==ETIMEDOUT?0:1;
		}
	}
	if(options.zero_io){close(fd);return 0;}
	if(options.exec_path)status=nc_exec_connected(fd,options.exec_path);
	else status=nc_copy_data(fd,options.udp,&options);
	close(fd);
	return status;
}
