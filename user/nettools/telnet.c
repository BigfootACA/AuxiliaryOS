/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"nettools.h"
#include<netdb.h>
#include<netinet/tcp.h>
#include<poll.h>
#include<signal.h>
#include<termios.h>

#define TELNET_IAC  255
#define TELNET_DONT 254
#define TELNET_DO   253
#define TELNET_WONT 252
#define TELNET_WILL 251
#define TELNET_SB   250
#define TELNET_SE   240

#define TELNET_BINARY      0
#define TELNET_ECHO        1
#define TELNET_SGA         3
#define TELNET_TTYPE       24
#define TELNET_NAWS        31
#define TELNET_NEW_ENVIRON 39

#define TELNET_IS    0
#define TELNET_SEND  1
#define TELNET_VAR   0
#define TELNET_VALUE 1

#define TELNET_BUFFER_SIZE 8192
#define TELNET_SUBNEG_SIZE 512

typedef struct telnet_options{
	const char*user;
	const char*bind_address;
	const char*terminal;
	int family;
	uint8_t escape;
	bool escape_enabled;
	bool autologin;
	bool binary_input;
	bool binary_output;
	bool debug;
}telnet_options;

typedef struct telnet_buffer{
	uint8_t data[TELNET_BUFFER_SIZE];
	size_t offset;
	size_t length;
}telnet_buffer;

typedef enum telnet_state{
	TELNET_DATA,
	TELNET_COMMAND,
	TELNET_OPTION,
	TELNET_SUBNEG_OPTION,
	TELNET_SUBNEG_DATA,
	TELNET_SUBNEG_IAC,
}telnet_state;

typedef struct telnet_parser{
	telnet_state state;
	uint8_t verb;
	uint8_t subneg_option;
	uint8_t subneg[TELNET_SUBNEG_SIZE];
	size_t subneg_length;
	bool pending_cr;
}telnet_parser;

typedef struct telnet_session{
	int socket_fd;
	telnet_options options;
	telnet_buffer to_network;
	telnet_buffer to_terminal;
	telnet_parser parser;
	struct termios saved_termios;
	bool have_termios;
	bool remote_echo;
	bool local_options[256];
	bool remote_options[256];
	bool input_eof;
	bool network_eof;
	bool write_shutdown;
	bool escape_command;
	bool escape_skip_eol;
}telnet_session;

static volatile int telnet_window_changed;

static void telnet_help(void){
	puts("Usage: telnet [OPTION...] HOST [PORT]\n"
	     "Connect to a remote system using the Telnet protocol.\n\n"
	     "  -4, --ipv4              use only IPv4\n"
	     "  -6, --ipv6              use only IPv6\n"
	     "  -8, --binary            use 8-bit input and output\n"
	     "  -L, --binary-output     use 8-bit output\n"
	     "  -a, --login             log in using $USER\n"
	     "  -l, --user=USER         request automatic login as USER\n"
	     "  -K, --no-login          disable automatic login\n"
	     "  -b, --bind=ADDRESS      bind to a local address\n"
	     "  -e, --escape=CHAR       set the escape character (default ^])\n"
	     "  -E, --no-escape         disable the escape character\n"
	     "  -d, --debug             print Telnet negotiations\n"
	     "  -V, --version           display version information and exit\n"
	     "  -h, --help              display this help and exit\n\n"
	     "Options may appear before or after operands. -- ends option parsing.");
}

static void telnet_version(void){
	puts("telnet (AuxiliaryOS nettools)");
}

static size_t telnet_buffer_space(const telnet_buffer*buffer){
	return sizeof(buffer->data)-buffer->length;
}

static void telnet_buffer_compact(telnet_buffer*buffer){
	if(!buffer->offset)return;
	if(buffer->length)memmove(buffer->data,buffer->data+buffer->offset,buffer->length);
	buffer->offset=0;
}

static bool telnet_buffer_append(
	telnet_buffer*buffer,const void*data,size_t length
){
	if(length>telnet_buffer_space(buffer))return false;
	if(buffer->offset+buffer->length+length>sizeof(buffer->data))
		telnet_buffer_compact(buffer);
	memcpy(buffer->data+buffer->offset+buffer->length,data,length);
	buffer->length+=length;
	return true;
}

static bool telnet_buffer_byte(telnet_buffer*buffer,uint8_t value){
	return telnet_buffer_append(buffer,&value,1);
}

static void telnet_buffer_consume(telnet_buffer*buffer,size_t length){
	if(length>buffer->length)length=buffer->length;
	buffer->offset+=length;
	buffer->length-=length;
	if(!buffer->length)buffer->offset=0;
}

static bool telnet_queue_command(
	telnet_session*session,uint8_t verb,uint8_t option
){
	uint8_t command[]={TELNET_IAC,verb,option};
	if(session->options.debug)
		net_error("send %u %u",(unsigned)verb,(unsigned)option);
	return telnet_buffer_append(&session->to_network,command,sizeof(command));
}

static bool telnet_queue_subneg(
	telnet_session*session,uint8_t option,const uint8_t*data,size_t length
){
	uint8_t begin[]={TELNET_IAC,TELNET_SB,option};
	uint8_t end[]={TELNET_IAC,TELNET_SE};
	if(telnet_buffer_space(&session->to_network)<sizeof(begin)+sizeof(end)+length*2)
		return false;
	telnet_buffer_append(&session->to_network,begin,sizeof(begin));
	for(size_t i=0;i<length;i++){
		telnet_buffer_byte(&session->to_network,data[i]);
		if(data[i]==TELNET_IAC)telnet_buffer_byte(&session->to_network,TELNET_IAC);
	}
	return telnet_buffer_append(&session->to_network,end,sizeof(end));
}

static void telnet_set_terminal(telnet_session*session,bool remote_echo){
	struct termios mode;
	(void)remote_echo;
	if(!session->have_termios)return;
	mode=session->saved_termios;
	mode.c_iflag&=~(IGNBRK|BRKINT|INLCR|IGNCR|ICRNL|IXON);
	mode.c_oflag&=~OPOST;
	mode.c_lflag&=~(ECHO|ICANON|ISIG|IEXTEN);
	mode.c_cflag&=~CSIZE;
	mode.c_cflag|=CS8;
	mode.c_cc[VMIN]=1;
	mode.c_cc[VTIME]=0;
	(void)tcsetattr(STDIN_FILENO,TCSADRAIN,&mode);
}

static void telnet_restore_terminal(telnet_session*session){
	if(session->have_termios)
		(void)tcsetattr(STDIN_FILENO,TCSADRAIN,&session->saved_termios);
}

static bool telnet_send_window(telnet_session*session){
	struct winsize size={0};
	uint8_t payload[4];
	if(ioctl(STDIN_FILENO,TIOCGWINSZ,&size)<0)return true;
	payload[0]=(uint8_t)(size.ws_col>>8),payload[1]=(uint8_t)size.ws_col;
	payload[2]=(uint8_t)(size.ws_row>>8),payload[3]=(uint8_t)size.ws_row;
	return telnet_queue_subneg(session,TELNET_NAWS,payload,sizeof(payload));
}

static bool telnet_send_terminal_type(telnet_session*session){
	uint8_t payload[256];
	size_t length=session->options.terminal?strlen(session->options.terminal):0;
	if(length>sizeof(payload)-1)length=sizeof(payload)-1;
	payload[0]=TELNET_IS;
	if(length)memcpy(payload+1,session->options.terminal,length);
	return telnet_queue_subneg(session,TELNET_TTYPE,payload,length+1);
}

static bool telnet_send_user(telnet_session*session){
	uint8_t payload[512];
	size_t length=session->options.user?strlen(session->options.user):0,used=0;
	if(length>sizeof(payload)-8)length=sizeof(payload)-8;
	payload[used++]=TELNET_IS;
	payload[used++]=TELNET_VAR;
	memcpy(payload+used,"USER",4),used+=4;
	payload[used++]=TELNET_VALUE;
	if(length)memcpy(payload+used,session->options.user,length),used+=length;
	return telnet_queue_subneg(session,TELNET_NEW_ENVIRON,payload,used);
}

static bool telnet_accept_remote(const telnet_session*session,uint8_t option){
	return option==TELNET_ECHO||option==TELNET_SGA||
		(option==TELNET_BINARY&&session->options.binary_input);
}

static bool telnet_accept_local(const telnet_session*session,uint8_t option){
	return option==TELNET_SGA||
		(option==TELNET_BINARY&&session->options.binary_output)||
		(option==TELNET_TTYPE&&session->options.terminal)||
		option==TELNET_NAWS||
		(option==TELNET_NEW_ENVIRON&&session->options.autologin&&session->options.user);
}

static bool telnet_negotiate(
	telnet_session*session,uint8_t verb,uint8_t option
){
	bool accept;
	if(session->options.debug)
		net_error("receive %u %u",(unsigned)verb,(unsigned)option);
	switch(verb){
	case TELNET_WILL:
		accept=telnet_accept_remote(session,option);
		if(accept!=session->remote_options[option]||!accept){
			if(!telnet_queue_command(session,accept?TELNET_DO:TELNET_DONT,option))
				return false;
			session->remote_options[option]=accept;
		}
		if(option==TELNET_ECHO&&accept&&!session->remote_echo){
			session->remote_echo=true;
			telnet_set_terminal(session,true);
		}
		break;
	case TELNET_WONT:
		if(session->remote_options[option]&&
		   !telnet_queue_command(session,TELNET_DONT,option))return false;
		session->remote_options[option]=false;
		if(option==TELNET_ECHO&&session->remote_echo){
			session->remote_echo=false;
			telnet_set_terminal(session,false);
		}
		break;
	case TELNET_DO:
		accept=telnet_accept_local(session,option);
		if(accept!=session->local_options[option]||!accept){
			if(!telnet_queue_command(session,accept?TELNET_WILL:TELNET_WONT,option))
				return false;
			session->local_options[option]=accept;
		}
		if(accept&&option==TELNET_NAWS&&!telnet_send_window(session))return false;
		break;
	case TELNET_DONT:
		if(session->local_options[option]&&
		   !telnet_queue_command(session,TELNET_WONT,option))return false;
		session->local_options[option]=false;
		break;
	default:break;
	}
	return true;
}

static bool telnet_apply_subneg(telnet_session*session){
	telnet_parser*parser=&session->parser;
	if(parser->subneg_option==TELNET_TTYPE&&parser->subneg_length&&
	   parser->subneg[0]==TELNET_SEND&&session->local_options[TELNET_TTYPE])
		return telnet_send_terminal_type(session);
	if(parser->subneg_option==TELNET_NEW_ENVIRON&&parser->subneg_length&&
	   parser->subneg[0]==TELNET_SEND&&session->local_options[TELNET_NEW_ENVIRON])
		return telnet_send_user(session);
	return true;
}

static bool telnet_terminal_byte(telnet_session*session,uint8_t value){
	if(session->parser.pending_cr){
		session->parser.pending_cr=false;
		if(value==0)return true;
	}
	if(value=='\r')session->parser.pending_cr=true;
	return telnet_buffer_byte(&session->to_terminal,value);
}

static bool telnet_decode(
	telnet_session*session,const uint8_t*data,size_t length
){
	telnet_parser*parser=&session->parser;
	for(size_t i=0;i<length;i++){
		uint8_t value=data[i];
		switch(parser->state){
		case TELNET_DATA:
			if(value==TELNET_IAC)parser->state=TELNET_COMMAND;
			else if(!telnet_terminal_byte(session,value))return false;
			break;
		case TELNET_COMMAND:
			if(value==TELNET_IAC){
				if(!telnet_terminal_byte(session,value))return false;
				parser->state=TELNET_DATA;
			}else if(value==TELNET_WILL||value==TELNET_WONT||
			         value==TELNET_DO||value==TELNET_DONT){
				parser->verb=value,parser->state=TELNET_OPTION;
			}else if(value==TELNET_SB)parser->state=TELNET_SUBNEG_OPTION;
			else parser->state=TELNET_DATA;
			break;
		case TELNET_OPTION:
			if(!telnet_negotiate(session,parser->verb,value))return false;
			parser->state=TELNET_DATA;
			break;
		case TELNET_SUBNEG_OPTION:
			parser->subneg_option=value,parser->subneg_length=0;
			parser->state=TELNET_SUBNEG_DATA;
			break;
		case TELNET_SUBNEG_DATA:
			if(value==TELNET_IAC)parser->state=TELNET_SUBNEG_IAC;
			else if(parser->subneg_length<sizeof(parser->subneg))
				parser->subneg[parser->subneg_length++]=value;
			break;
		case TELNET_SUBNEG_IAC:
			if(value==TELNET_SE){
				if(!telnet_apply_subneg(session))return false;
				parser->state=TELNET_DATA;
			}else{
				if(value==TELNET_IAC&&parser->subneg_length<sizeof(parser->subneg))
					parser->subneg[parser->subneg_length++]=value;
				parser->state=TELNET_SUBNEG_DATA;
			}
			break;
		}
	}
	return true;
}

static void telnet_menu(telnet_session*session,uint8_t command){
	switch(command){
	case 'q':case 'e':
		session->input_eof=true;
		session->network_eof=true;
		break;
	case 'c':
		(void)write(STDOUT_FILENO,"\r\n",2);
		break;
	case 'l':
		session->remote_echo=false;
		telnet_set_terminal(session,false);
		(void)write(STDOUT_FILENO,"\r\nLocal echo enabled.\r\n",23);
		break;
	case 'r':
		session->remote_echo=true;
		telnet_set_terminal(session,true);
		(void)write(STDOUT_FILENO,"\r\nLocal echo disabled.\r\n",24);
		break;
	default:
		{
			static const char help[]=
				"\r\nCommands: c continue, l local echo, r remote echo, q quit\r\n";
			(void)write(STDOUT_FILENO,help,sizeof(help)-1);
		}
		break;
	}
}

static bool telnet_encode_input(
	telnet_session*session,const uint8_t*data,size_t length
){
	for(size_t i=0;i<length;i++){
		uint8_t value=data[i];
		if(session->escape_skip_eol&&(value=='\r'||value=='\n'))continue;
		if(session->escape_skip_eol)session->escape_skip_eol=false;
		if(session->escape_command){
			session->escape_command=false;
			session->escape_skip_eol=true;
			telnet_menu(session,value);
			continue;
		}
		if(session->options.escape_enabled&&value==session->options.escape){
			session->escape_command=true;
			(void)write(STDOUT_FILENO,"\r\ntelnet> ",10);
			continue;
		}
		if(!session->remote_echo){
			if(value=='\r'||value=='\n')
				(void)write(STDOUT_FILENO,"\r\n",2);
			else (void)write(STDOUT_FILENO,&value,1);
		}
		if(value==TELNET_IAC){
			if(!telnet_buffer_byte(&session->to_network,TELNET_IAC)||
			   !telnet_buffer_byte(&session->to_network,TELNET_IAC))return false;
		}else if(!session->options.binary_output&&(value=='\r'||value=='\n')){
			uint8_t newline[2]={'\r','\n'};
			if(!telnet_buffer_append(&session->to_network,newline,sizeof(newline)))
				return false;
		}else if(!telnet_buffer_byte(&session->to_network,value))return false;
	}
	return true;
}

static int telnet_bind_socket(int fd,int family,const char*address){
	struct addrinfo hints={
		.ai_family=family,.ai_socktype=SOCK_STREAM,.ai_protocol=IPPROTO_TCP,
	},*results=NULL;
	int lookup=getaddrinfo(address,"0",&hints,&results),status=-1,saved=EADDRNOTAVAIL;
	if(lookup){net_error("%s: %s",address,gai_strerror(lookup));return -1;}
	for(struct addrinfo*at=results;at;at=at->ai_next){
		if(at->ai_family!=family)continue;
		if(bind(fd,at->ai_addr,at->ai_addrlen)==0){status=0;break;}
		saved=errno;
	}
	freeaddrinfo(results);
	if(status<0)errno=saved;
	return status;
}


static int telnet_connect(
	const char*host,const char*service,const telnet_options*options,
	char*numeric,size_t numeric_size
){
	struct addrinfo hints={
		.ai_family=options->family,.ai_socktype=SOCK_STREAM,
		.ai_protocol=IPPROTO_TCP,
	},*addresses=NULL;
	int lookup=getaddrinfo(host,service,&hints,&addresses),saved=EHOSTUNREACH;
	if(lookup){net_error("%s: %s",host,gai_strerror(lookup));return -1;}
	for(struct addrinfo*at=addresses;at;at=at->ai_next){
		int fd,one=1;
		if(at->ai_family!=AF_INET&&at->ai_family!=AF_INET6)continue;
		fd=socket(at->ai_family,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
		if(fd<0){saved=errno;continue;}
		if(options->bind_address&&
		   telnet_bind_socket(fd,at->ai_family,options->bind_address)<0){
			saved=errno;close(fd);continue;
		}
		(void)setsockopt(fd,SOL_SOCKET,SO_KEEPALIVE,&one,sizeof(one));
		(void)setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&one,sizeof(one));
		if(connect(fd,at->ai_addr,at->ai_addrlen)==0){
			if(getnameinfo(at->ai_addr,at->ai_addrlen,numeric,(socklen_t)numeric_size,
				NULL,0,NI_NUMERICHOST)!=0)strlcpy(numeric,host,numeric_size);
			freeaddrinfo(addresses);
			return fd;
		}
		saved=errno;
		close(fd);
	}
	freeaddrinfo(addresses);
	errno=saved;
	return -1;
}

static void telnet_sigwinch(int signal){
	(void)signal;
	telnet_window_changed=1;
}

static int telnet_relay(telnet_session*session){
	int flags=fcntl(session->socket_fd,F_GETFL);
	if(flags>=0)(void)fcntl(session->socket_fd,F_SETFL,(uintn_t)(flags|O_NONBLOCK));
	for(;;){
		struct pollfd descriptors[3]={
			{.fd=session->socket_fd},{.fd=STDIN_FILENO},{.fd=STDOUT_FILENO},
		};
		int ready;
		if(telnet_window_changed){
			telnet_window_changed=0;
			if(session->local_options[TELNET_NAWS]&&!telnet_send_window(session)){
				errno=ENOBUFS;return 1;
			}
		}
		if(!session->network_eof&&telnet_buffer_space(&session->to_terminal)>=1024&&
		   telnet_buffer_space(&session->to_network)>=2048)
			descriptors[0].events|=POLLIN;
		if(session->to_network.length)descriptors[0].events|=POLLOUT;
		if(!session->input_eof&&telnet_buffer_space(&session->to_network)>=1024)
			descriptors[1].events=POLLIN;
		if(session->to_terminal.length)descriptors[2].events=POLLOUT;
		if(session->network_eof&&!session->to_terminal.length)break;
		ready=poll(descriptors,3,-1);
		if(ready<0){
			if(errno==EINTR)continue;
			net_perror("poll");return 1;
		}
		if(descriptors[0].revents&POLLNVAL){
			errno=EBADF;net_perror("socket");return 1;
		}
		if(session->to_terminal.length&&
		   descriptors[2].revents&(POLLNVAL|POLLERR|POLLHUP)){
			errno=EPIPE;net_perror("stdout");return 1;
		}
		if(!session->input_eof&&descriptors[1].revents&POLLNVAL)
			session->input_eof=true;
		if(descriptors[0].revents&POLLOUT){
			ssize_t sent=send(session->socket_fd,
				session->to_network.data+session->to_network.offset,
				session->to_network.length,MSG_DONTWAIT|MSG_NOSIGNAL);
			if(sent>0)telnet_buffer_consume(&session->to_network,(size_t)sent);
			else if(sent<0&&errno!=EINTR&&errno!=EAGAIN&&errno!=EWOULDBLOCK){
				net_perror("send");return 1;
			}
		}
		if(session->input_eof&&!session->to_network.length&&!session->write_shutdown){
			(void)shutdown(session->socket_fd,SHUT_WR);
			session->write_shutdown=true;
		}
		if(descriptors[2].revents&POLLOUT){
			ssize_t put=write(STDOUT_FILENO,
				session->to_terminal.data+session->to_terminal.offset,
				session->to_terminal.length);
			if(put>0)telnet_buffer_consume(&session->to_terminal,(size_t)put);
			else if(put<0&&errno!=EINTR&&errno!=EAGAIN){net_perror("stdout");return 1;}
		}
		if(descriptors[1].revents&(POLLIN|POLLERR|POLLHUP)){
			uint8_t input[512];
			ssize_t got=read(STDIN_FILENO,input,sizeof(input));
			if(got>0){
				if(!telnet_encode_input(session,input,(size_t)got)){
					errno=ENOBUFS;return 1;
				}
			}else if(!got)session->input_eof=true;
			else if(errno!=EINTR&&errno!=EAGAIN){net_perror("stdin");return 1;}
		}
		if(descriptors[0].revents&(POLLIN|POLLERR|POLLHUP|POLLRDHUP)){
			uint8_t input[1024];
			ssize_t got=recv(session->socket_fd,input,sizeof(input),MSG_DONTWAIT);
			if(got>0){
				if(!telnet_decode(session,input,(size_t)got)){
					errno=ENOBUFS;return 1;
				}
			}else if(!got)session->network_eof=true;
			else if(errno!=EINTR&&errno!=EAGAIN&&errno!=EWOULDBLOCK){
				net_perror("receive");return 1;
			}else if(descriptors[0].revents&(POLLERR|POLLHUP|POLLRDHUP))
				session->network_eof=true;
		}
	}
	return 0;
}

static int telnet_parse_escape(const char*text,uint8_t*value){
	if(!text||!*text)return -1;
	if(text[0]=='^'&&text[1]&&text[2]==0){
		if(text[1]=='?')*value=0x7f;
		else *value=(uint8_t)(toupper((unsigned char)text[1])&0x1f);
		return 0;
	}
	if(text[1])return -1;
	*value=(uint8_t)text[0];
	return 0;
}

static void telnet_escape_name(uint8_t value,char*text,size_t size){
	if(value<32)snprintf(text,size,"^%c",(char)(value+'@'));
	else if(value==0x7f)strlcpy(text,"^?",size);
	else snprintf(text,size,"%c",(char)value);
}

int telnet_main(int argc,char**argv){
	static const struct option long_options[]={
		{"ipv4",no_argument,NULL,'4'},
		{"ipv6",no_argument,NULL,'6'},
		{"binary",no_argument,NULL,'8'},
		{"binary-output",no_argument,NULL,'L'},
		{"login",no_argument,NULL,'a'},
		{"user",required_argument,NULL,'l'},
		{"no-login",no_argument,NULL,'K'},
		{"bind",required_argument,NULL,'b'},
		{"escape",required_argument,NULL,'e'},
		{"no-escape",no_argument,NULL,'E'},
		{"debug",no_argument,NULL,'d'},
		{"version",no_argument,NULL,'V'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	static telnet_session session;
	const char*host,*port="23",*escape_text=NULL;
	char numeric[NI_MAXHOST],escape_name[8];
	bool no_login=false;
	int option,status;
	memzero(&session,sizeof(session));
	session.socket_fd=-1;
	session.options.family=AF_UNSPEC;
	session.options.escape=0x1d;
	session.options.escape_enabled=true;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"468LaKl:b:e:EdVh",long_options,NULL))!=-1){
		switch(option){
		case '4':
			if(session.options.family==AF_INET6){net_error("-4 and -6 are mutually exclusive");return 2;}
			session.options.family=AF_INET;break;
		case '6':
			if(session.options.family==AF_INET){net_error("-4 and -6 are mutually exclusive");return 2;}
			session.options.family=AF_INET6;break;
		case '8':session.options.binary_input=true;session.options.binary_output=true;break;
		case 'L':session.options.binary_output=true;break;
		case 'a':session.options.autologin=true;break;
		case 'l':session.options.user=optarg;session.options.autologin=true;break;
		case 'K':no_login=true;session.options.autologin=false;session.options.user=NULL;break;
		case 'b':session.options.bind_address=optarg;break;
		case 'e':escape_text=optarg;session.options.escape_enabled=true;break;
		case 'E':session.options.escape_enabled=false;break;
		case 'd':session.options.debug=true;break;
		case 'V':telnet_version();return 0;
		case 'h':telnet_help();return 0;
		default:telnet_help();return 2;
		}
	}
	if(argc-optind<1||argc-optind>2){telnet_help();return 2;}
	host=argv[optind++];
	if(optind<argc)port=argv[optind];
	if(escape_text&&telnet_parse_escape(escape_text,&session.options.escape)<0){
		net_error("invalid escape character '%s'",escape_text);return 2;
	}
	if(session.options.autologin&&!session.options.user&&!no_login)
		session.options.user=getenv("USER");
	if(!session.options.user)session.options.autologin=false;
	session.options.terminal=getenv("TERM");
	session.socket_fd=telnet_connect(host,port,&session.options,numeric,sizeof(numeric));
	if(session.socket_fd<0){net_perror(host);return 1;}
	telnet_escape_name(session.options.escape,escape_name,sizeof(escape_name));
	printf("Trying %s...\nConnected to %s.\n",numeric,host);
	if(session.options.escape_enabled)
		printf("Escape character is '%s'.\n",escape_name);
	if(tcgetattr(STDIN_FILENO,&session.saved_termios)==0){
		session.have_termios=true;
		telnet_set_terminal(&session,false);
	}
	(void)signal(SIGPIPE,SIG_IGN);
	(void)signal(SIGWINCH,telnet_sigwinch);
	status=telnet_relay(&session);
	telnet_restore_terminal(&session);
	close(session.socket_fd);
	puts("Connection closed by foreign host.");
	return status;
}
