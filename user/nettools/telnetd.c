/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Small Telnet server built around the Unix98 PTY API.  Protocol handling is
 * deliberately kept here; login and terminal line editing belong to the
 * child attached to the PTY slave.
 */

#include"nettools.h"
#include<netdb.h>
#include<netinet/tcp.h>
#include<poll.h>
#include<pty.h>
#include<signal.h>
#include<sys/wait.h>
#include<termios.h>

#define TELNET_IAC  255
#define TELNET_DONT 254
#define TELNET_DO   253
#define TELNET_WONT 252
#define TELNET_WILL 251
#define TELNET_SB   250
#define TELNET_SE   240

#define TELOPT_ECHO     1
#define TELOPT_SGA      3
#define TELOPT_NAWS     31
#define TELOPT_LINEMODE 34

#define TELNET_BUFFER 8192

typedef struct telnetd_options{
	const char*login;
	const char*issue;
	const char*bind;
	const char*port;
	bool foreground;
	bool inetd;
	bool close_on_exit;
	bool keepalive;
	bool reverse_lookup;
	bool line_mode;
	unsigned debug;
}telnetd_options;

typedef struct telnet_buffer{
	uint8_t data[TELNET_BUFFER];
	size_t offset;
	size_t length;
}telnet_buffer;

typedef enum telnet_parse_state{
	TELNET_DATA,
	TELNET_COMMAND,
	TELNET_COMMAND_OPTION,
	TELNET_SUBNEG_OPTION,
	TELNET_SUBNEG_DATA,
	TELNET_SUBNEG_IAC,
}telnet_parse_state;

typedef struct telnet_parser{
	telnet_parse_state state;
	uint8_t command;
	uint8_t subneg_option;
	uint8_t subneg[16];
	size_t subneg_length;
	bool pending_cr;
}telnet_parser;

static void telnetd_help(void){
	puts("Usage: telnetd [OPTION...]\n"
	     "Handle incoming Telnet connections using a pseudo terminal.\n\n"
	     "  -l, --login-program=FILE  execute FILE instead of /bin/login\n"
	     "  -E, --exec-login=FILE     alias for --login-program\n"
	     "  -f, --issue-file=FILE     display FILE before starting login\n"
	     "  -K, --close-on-exit       close when the login process exits\n"
	     "  -p, --port=PORT           listen on PORT (default 23)\n"
	     "  -b, --bind=ADDR[:PORT]    bind to an address and optional port\n"
	     "  -F, --foreground          stay in the foreground\n"
	     "  -i, --inetd               serve the connection on standard input\n"
	     "  -n, --no-keepalive        disable TCP keepalive\n"
	     "  -U, --reverse-lookup      require a reverse DNS name for clients\n"
	     "      --linemode[=MODE]     request Telnet line mode\n"
	     "      --no-hostinfo         do not display an issue file\n"
	     "  -D, --debug[=LEVEL]       enable diagnostic messages\n"
	     "  -v, --verbose             increase diagnostic output\n"
	     "      --usage               display a short usage message\n"
	     "  -V, --version             display version information\n"
	     "  -h, --help                display this help and exit");
}

static size_t telnet_buffer_space(telnet_buffer*buffer){
	return sizeof(buffer->data)-buffer->length;
}

static void telnet_buffer_compact(telnet_buffer*buffer){
	if(!buffer->offset)return;
	if(buffer->length)memmove(
		buffer->data,buffer->data+buffer->offset,buffer->length
	);
	buffer->offset=0;
}

static bool telnet_buffer_append(
	telnet_buffer*buffer,const void*data,size_t length
){
	if(telnet_buffer_space(buffer)<length)return false;
	if(buffer->offset+buffer->length+length>sizeof(buffer->data))
		telnet_buffer_compact(buffer);
	memcpy(buffer->data+buffer->offset+buffer->length,data,length);
	buffer->length+=length;
	return true;
}

static void telnet_buffer_consume(telnet_buffer*buffer,size_t length){
	if(length>buffer->length)length=buffer->length;
	buffer->offset+=length;
	buffer->length-=length;
	if(!buffer->length)buffer->offset=0;
}

static bool telnet_queue_command(
	telnet_buffer*output,uint8_t command,uint8_t option
){
	uint8_t message[]={TELNET_IAC,command,option};
	return telnet_buffer_append(output,message,sizeof(message));
}

static void telnet_negotiate(
	telnet_buffer*output,uint8_t command,uint8_t option
){
	switch(command){
		case TELNET_WILL:
			telnet_queue_command(output,
				option==TELOPT_SGA||option==TELOPT_NAWS?TELNET_DO:TELNET_DONT,
				option);
			break;
		case TELNET_DO:
			telnet_queue_command(output,
				option==TELOPT_ECHO||option==TELOPT_SGA?TELNET_WILL:TELNET_WONT,
				option);
			break;
		default:break;
	}
}


static void telnet_apply_subneg(telnet_parser*parser,int master){
	if(parser->subneg_option==TELOPT_NAWS&&parser->subneg_length>=4){
		struct winsize size={
			.ws_col=(uint16_t)(parser->subneg[0]<<8|parser->subneg[1]),
			.ws_row=(uint16_t)(parser->subneg[2]<<8|parser->subneg[3]),
		};
		(void)ioctl(master,TIOCSWINSZ,&size);
	}
}

static bool telnet_data_byte(telnet_parser*parser,telnet_buffer*input,uint8_t value){
	if(parser->pending_cr){
		uint8_t translated=value=='\n'?'\n':'\r';
		if(!telnet_buffer_append(input,&translated,1))return false;
		parser->pending_cr=false;
		if(value==0||value=='\n')return true;
	}
	if(value=='\r'){parser->pending_cr=true;return true;}
	return telnet_buffer_append(input,&value,1);
}

static bool telnet_decode(
	telnet_parser*parser,telnet_buffer*input,telnet_buffer*output,
	const uint8_t*data,size_t length,int master
){
	for(size_t i=0;i<length;i++){
		uint8_t value=data[i];
		switch(parser->state){
			case TELNET_DATA:
				if(value==TELNET_IAC)parser->state=TELNET_COMMAND;
				else if(!telnet_data_byte(parser,input,value))return false;
				break;
			case TELNET_COMMAND:
				if(value==TELNET_IAC){
					if(!telnet_data_byte(parser,input,value))return false;
					parser->state=TELNET_DATA;
				}else if(value==TELNET_WILL||value==TELNET_WONT||
				         value==TELNET_DO||value==TELNET_DONT){
					parser->command=value;
					parser->state=TELNET_COMMAND_OPTION;
				}else if(value==TELNET_SB){
					parser->state=TELNET_SUBNEG_OPTION;
				}else parser->state=TELNET_DATA;
				break;
			case TELNET_COMMAND_OPTION:
				telnet_negotiate(output,parser->command,value);
				parser->state=TELNET_DATA;
				break;
			case TELNET_SUBNEG_OPTION:
				parser->subneg_option=value;
				parser->subneg_length=0;
				parser->state=TELNET_SUBNEG_DATA;
				break;
			case TELNET_SUBNEG_DATA:
				if(value==TELNET_IAC)parser->state=TELNET_SUBNEG_IAC;
				else if(parser->subneg_length<sizeof(parser->subneg))
					parser->subneg[parser->subneg_length++]=value;
				break;
			case TELNET_SUBNEG_IAC:
				if(value==TELNET_SE){
					telnet_apply_subneg(parser,master);
					parser->state=TELNET_DATA;
				}else{
					if(value==TELNET_IAC&&
					   parser->subneg_length<sizeof(parser->subneg))
						parser->subneg[parser->subneg_length++]=value;
					parser->state=TELNET_SUBNEG_DATA;
				}
				break;
		}
	}
	return true;
}

static bool telnet_encode(
	telnet_buffer*output,const uint8_t*data,size_t length
){
	for(size_t i=0;i<length;i++){
		if(!telnet_buffer_append(output,&data[i],1))return false;
		if(data[i]==TELNET_IAC&&
		   !telnet_buffer_append(output,&data[i],1))return false;
	}
	return true;
}

static int telnet_send_all(int fd,const void*data,size_t length){
	const uint8_t*at=data;
	while(length){
		ssize_t sent=send(fd,at,length,MSG_NOSIGNAL);
		if(sent>0){at+=sent,length-=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		return -1;
	}
	return 0;
}

static void telnet_send_issue(int fd,const char*path){
	char*data=NULL;
	uint8_t*encoded=NULL;
	size_t length=0,used=0;
	if(!path||!(data=malloc(4096))||!(encoded=malloc(8192))){
		if(data)free(data);
		return;
	}
	if(net_read_file(path,data,4096,&length)<0){free(encoded);free(data);return;}
	for(size_t i=0;i<length&&used<8192;i++){
		if(data[i]=='\n'&&(i==0||data[i-1]!='\r')&&used<8192)
			encoded[used++]='\r';
		if(used>=8192)break;
		encoded[used++]=(uint8_t)data[i];
		if((uint8_t)data[i]==TELNET_IAC&&used<8192)
			encoded[used++]=TELNET_IAC;
	}
	(void)telnet_send_all(fd,encoded,used);
	free(encoded);
	free(data);
}

static int telnet_relay(
	int socket_fd,int master,pid_t child,const telnetd_options*options
){
	telnet_buffer*buffers=calloc(2,sizeof(*buffers));
	telnet_buffer*to_pty=buffers,*to_network=buffers?buffers+1:NULL;
	telnet_parser parser={0};
	bool socket_eof=false,pty_eof=false,child_done=false;
	int status=0;
	if(!buffers){net_perror("calloc");return 1;}
	{
		int flags=fcntl(socket_fd,F_GETFL);
		if(flags>=0)(void)fcntl(socket_fd,F_SETFL,(uintn_t)(flags|O_NONBLOCK));
		flags=fcntl(master,F_GETFL);
		if(flags>=0)(void)fcntl(master,F_SETFL,(uintn_t)(flags|O_NONBLOCK));
	}
	for(;;){
		struct pollfd descriptors[2]={
			{.fd=socket_fd},{.fd=master},
		};
		int ready,child_status;
		pid_t waited;
		if(!child_done){
			waited=waitpid(child,&child_status,WNOHANG);
			if(waited==child){
				child_done=true;
				if(options->close_on_exit)break;
			}
		}
		if(socket_eof&&to_pty->length==0)break;
		if(pty_eof&&to_network->length==0)break;
		if(!socket_eof&&telnet_buffer_space(to_pty)>=512&&
		   telnet_buffer_space(to_network)>=1536)
			descriptors[0].events|=POLLIN;
		if(to_network->length)descriptors[0].events|=POLLOUT;
		if(!pty_eof&&telnet_buffer_space(to_network)>=1024)
			descriptors[1].events|=POLLIN;
		if(to_pty->length)descriptors[1].events|=POLLOUT;
		ready=poll(descriptors,2,-1);
		if(ready<0){
			if(errno==EINTR)continue;
			net_perror("poll");status=1;break;
		}
		if(descriptors[0].revents&POLLNVAL||descriptors[1].revents&POLLNVAL){
			errno=EBADF;net_perror("poll");status=1;break;
		}
		if(to_network->length&&descriptors[0].revents&(
			POLLOUT|POLLERR|POLLHUP
		)){
			ssize_t sent=send(
				socket_fd,to_network->data+to_network->offset,
				to_network->length,MSG_DONTWAIT|MSG_NOSIGNAL
			);
			if(sent>0)telnet_buffer_consume(to_network,(size_t)sent);
			else if(!sent)socket_eof=true;
			else if(sent<0&&errno!=EAGAIN&&errno!=EINTR){
				socket_eof=true;
				if(options->debug)net_perror("send");
			}
		}
		if(to_pty->length&&descriptors[1].revents&(
			POLLOUT|POLLERR|POLLHUP
		)){
			ssize_t wrote=write(
				master,to_pty->data+to_pty->offset,to_pty->length
			);
			if(wrote>0)telnet_buffer_consume(to_pty,(size_t)wrote);
			else if(!wrote)pty_eof=true;
			else if(wrote<0&&errno!=EAGAIN&&errno!=EINTR)pty_eof=true;
		}
		if(!socket_eof&&descriptors[0].revents&(
			POLLIN|POLLHUP|POLLERR|POLLRDHUP
		)){
			uint8_t data[512];
			ssize_t received=recv(socket_fd,data,sizeof(data),MSG_DONTWAIT);
			if(received>0){
				if(!telnet_decode(&parser,to_pty,to_network,data,
					(size_t)received,master)){
					errno=ENOBUFS;net_perror("Telnet input");status=1;break;
				}
			}else if(received==0){
				if(parser.pending_cr){
					uint8_t cr='\r';
					(void)telnet_buffer_append(to_pty,&cr,1);
					parser.pending_cr=false;
				}
				socket_eof=true;
			}
			else if(errno!=EAGAIN&&errno!=EINTR){
				socket_eof=true;
				if(options->debug)net_perror("recv");
			}else if(descriptors[0].revents&(POLLERR|POLLHUP|POLLRDHUP))
				socket_eof=true;
		}
		if(!pty_eof&&descriptors[1].revents&(
			POLLIN|POLLHUP|POLLERR|POLLRDHUP
		)){
			uint8_t data[512];
			ssize_t received=read(master,data,sizeof(data));
			if(received>0){
				if(!telnet_encode(to_network,data,(size_t)received)){
					errno=ENOBUFS;net_perror("Telnet output");status=1;break;
				}
			}else if(received==0)pty_eof=true;
			else if(errno!=EAGAIN&&errno!=EINTR)pty_eof=true;
			else if(descriptors[1].revents&(POLLERR|POLLHUP|POLLRDHUP))
				pty_eof=true;
		}
	}
	free(buffers);
	if(!child_done){
		(void)kill(child,SIGHUP);
		do child=waitpid(child,NULL,0);while(child<0&&errno==EINTR);
	}
	return status;
}

static int telnet_session(int socket_fd,const telnetd_options*options){
	static const uint8_t negotiation[]={
		TELNET_IAC,TELNET_WILL,TELOPT_ECHO,
		TELNET_IAC,TELNET_WILL,TELOPT_SGA,
		TELNET_IAC,TELNET_DO,TELOPT_SGA,
		TELNET_IAC,TELNET_DO,TELOPT_NAWS,
	};
	int master=-1,status;
	pid_t child;
	if(telnet_send_all(socket_fd,negotiation,sizeof(negotiation))<0){
		if(options->debug)net_perror("negotiate");
		return 1;
	}
	if(options->line_mode){
		uint8_t line[]={TELNET_IAC,TELNET_DO,TELOPT_LINEMODE};
		(void)telnet_send_all(socket_fd,line,sizeof(line));
	}
	telnet_send_issue(socket_fd,options->issue);
	child=forkpty(&master,NULL,NULL,NULL);
	if(child<0){net_perror("forkpty");return 1;}
	if(child==0){
		char*const arguments[]={(char*)options->login,NULL};
		if(socket_fd>STDERR_FILENO)close(socket_fd);
		execvp(options->login,arguments);
		net_perror(options->login);
		exit(errno==ENOENT?127:126);
	}
	status=telnet_relay(socket_fd,master,child,options);
	close(master);
	return status;
}

static int telnet_split_bind(
	const char*spec,char*host,size_t host_size,
	char*port,size_t port_size,const char*default_port
){
	const char*colon=NULL;
	if(!spec||!*spec){host[0]=0;strlcpy(port,default_port,port_size);return 0;}
	if(spec[0]=='['){
		const char*end=strchr(spec,']');
		if(!end||(end[1]&&end[1]!=':')||(size_t)(end-spec-1)>=host_size)
			return -1;
		memcpy(host,spec+1,(size_t)(end-spec-1));
		host[end-spec-1]=0;
		colon=end[1]?end+1:NULL;
	}else{
		const char*first=strchr(spec,':');
		const char*last=strrchr(spec,':');
		if(first&&first==last)colon=first;
		if((size_t)((colon?colon:spec+strlen(spec))-spec)>=host_size)return -1;
		memcpy(host,spec,(size_t)((colon?colon:spec+strlen(spec))-spec));
		host[(colon?colon:spec+strlen(spec))-spec]=0;
	}
	strlcpy(port,colon?colon+1:default_port,port_size);
	return *port?0:-1;
}

static int telnet_listener(const telnetd_options*options){
	struct addrinfo hints={
		.ai_family=AF_UNSPEC,.ai_socktype=SOCK_STREAM,
		.ai_protocol=IPPROTO_TCP,.ai_flags=AI_PASSIVE,
	};
	struct addrinfo*addresses=NULL,*address;
	char host[NI_MAXHOST],port[NI_MAXSERV];
	int result,fd=-1,one=1,saved=EADDRNOTAVAIL;
	if(telnet_split_bind(options->bind,host,sizeof(host),port,sizeof(port),
		options->port)<0){errno=EINVAL;return -1;}
	result=getaddrinfo(host[0]?host:NULL,port,&hints,&addresses);
	if(result){net_error("%s",gai_strerror(result));errno=EINVAL;return -1;}
	for(address=addresses;address;address=address->ai_next){
		fd=socket(address->ai_family,address->ai_socktype,address->ai_protocol);
		if(fd<0){saved=errno;continue;}
		(void)setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
		if(bind(fd,address->ai_addr,address->ai_addrlen)==0&&listen(fd,16)==0)break;
		saved=errno;
		close(fd),fd=-1;
	}
	freeaddrinfo(addresses);
	if(fd<0)errno=saved;
	return fd;
}

static bool telnet_reverse_ok(
	const struct sockaddr*address,socklen_t length,const telnetd_options*options
){
	char host[NI_MAXHOST];
	int result;
	if(!options->reverse_lookup)return true;
	result=getnameinfo(address,length,host,sizeof(host),NULL,0,NI_NAMEREQD);
	if(result){
		if(options->debug)net_error("reverse lookup failed: %s",gai_strerror(result));
		return false;
	}
	return true;
}

static int telnet_daemonize(void){
	pid_t child=fork();
	int nullfd;
	if(child<0)return -1;
	if(child>0)return 1;
	if(setsid()<0)return -1;
	nullfd=open("/dev/null",O_RDWR);
	if(nullfd>=0){
		(void)dup2(nullfd,STDIN_FILENO);
		(void)dup2(nullfd,STDOUT_FILENO);
		(void)dup2(nullfd,STDERR_FILENO);
		if(nullfd>STDERR_FILENO)close(nullfd);
	}
	return 0;
}

int telnetd_main(int argc,char**argv){
	enum{OPT_LINEMODE=256,OPT_NO_HOSTINFO,OPT_USAGE};
	static const struct option long_options[]={
		{"login-program",required_argument,NULL,'l'},
		{"exec-login",required_argument,NULL,'E'},
		{"issue-file",required_argument,NULL,'f'},
		{"close-on-exit",no_argument,NULL,'K'},
		{"port",required_argument,NULL,'p'},
		{"bind",required_argument,NULL,'b'},
		{"foreground",no_argument,NULL,'F'},
		{"inetd",no_argument,NULL,'i'},
		{"no-keepalive",no_argument,NULL,'n'},
		{"reverse-lookup",no_argument,NULL,'U'},
		{"linemode",optional_argument,NULL,OPT_LINEMODE},
		{"no-hostinfo",no_argument,NULL,OPT_NO_HOSTINFO},
		{"debug",optional_argument,NULL,'D'},
		{"verbose",no_argument,NULL,'v'},
		{"usage",no_argument,NULL,OPT_USAGE},
		{"version",no_argument,NULL,'V'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	telnetd_options options={
		.login="/bin/login",.issue="/etc/issue",.port="23",.keepalive=true,
	};
	int option,listener=-1,daemonized;
	net_reset_getopt();
	while((option=getopt_long(
		argc,argv,"l:E:f:Kp:b:FinUD::vVh",long_options,NULL
	))!=-1)switch(option){
		case 'l':case 'E':options.login=optarg;break;
		case 'f':options.issue=optarg;break;
		case 'K':options.close_on_exit=true;break;
		case 'p':options.port=optarg;break;
		case 'b':options.bind=optarg;break;
		case 'F':options.foreground=true;break;
		case 'i':options.inetd=true;options.foreground=true;break;
		case 'n':options.keepalive=false;break;
		case 'U':options.reverse_lookup=true;break;
		case 'D':
			options.debug=1;
			if(optarg){
				uint32_t level;
				if(!net_parse_u32(optarg,&level,10)){net_error("invalid debug level");return 2;}
				options.debug=level;
			}
			break;
		case 'v':options.debug++;break;
		case OPT_LINEMODE:options.line_mode=true;break;
		case OPT_NO_HOSTINFO:options.issue=NULL;break;
		case OPT_USAGE:puts("Usage: telnetd [OPTION...]");return 0;
		case 'V':puts("telnetd (AuxiliaryOS nettools) 1.0");return 0;
		case 'h':telnetd_help();return 0;
		default:telnetd_help();return 2;
	}
	if(optind!=argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
	if(!options.login||!*options.login||!options.port||!*options.port){
		net_error("login program and port must not be empty");return 2;
	}
	(void)signal(SIGPIPE,SIG_IGN);
	if(options.inetd)return telnet_session(STDIN_FILENO,&options);
	listener=telnet_listener(&options);
	if(listener<0){net_perror("listen");return 1;}
	if(!options.foreground){
		daemonized=telnet_daemonize();
		if(daemonized<0){net_perror("fork");close(listener);return 1;}
		if(daemonized>0){close(listener);return 0;}
	}
	for(;;){
		struct sockaddr_storage peer={0};
		socklen_t peer_length=sizeof(peer);
		int connected,one=1;
		pid_t child;
		while(waitpid(-1,NULL,WNOHANG)>0);
		connected=accept(listener,(struct sockaddr*)&peer,&peer_length);
		if(connected<0){
			if(errno==EINTR)continue;
			net_perror("accept");close(listener);return 1;
		}
		if(!telnet_reverse_ok((struct sockaddr*)&peer,peer_length,&options)){
			close(connected);continue;
		}
		if(options.keepalive)
			(void)setsockopt(connected,SOL_SOCKET,SO_KEEPALIVE,&one,sizeof(one));
		child=fork();
		if(child<0){net_perror("fork");close(connected);continue;}
		if(child==0){
			int status;
			close(listener);
			status=telnet_session(connected,&options);
			close(connected);
			exit(status);
		}
		close(connected);
	}
}
