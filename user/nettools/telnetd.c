/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Small Telnet server built around the Unix98 PTY API.  Protocol handling is
 * deliberately kept here; login and terminal line editing belong to the
 * child attached to the PTY slave.
 */

#include"nettools.h"
#include<coro.h>
#include<coro-file.h>
#include<coro-process.h>
#include<coro-sync.h>
#include<netdb.h>
#include<netinet/tcp.h>
#include<pty.h>
#include<signal.h>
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
#define TELNET_CHUNK 1024
#define TELNET_MAX_CLIENTS 128U
#define TELNET_LISTEN_BACKLOG (TELNET_MAX_CLIENTS+1U)
#define TELNET_STACK_SIZE (96U*1024U)
#define TELNET_RELAY_STACK_SIZE (48U*1024U)
#define TELNET_TASKS_PER_SESSION 7U
/* The session, relay tasks, and process reaper each reserve live stacks. */
#define TELNET_STACK_PER_SESSION \
	(TELNET_STACK_SIZE*2+TELNET_RELAY_STACK_SIZE*5)

static int telnet_fail(int error){
	errno=error;
	return -1;
}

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
	uint8_t*issue_data;
	size_t issue_length;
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

typedef struct telnet_chunk{
	size_t length;
	uint8_t data[TELNET_CHUNK];
}telnet_chunk;

typedef struct telnet_session{
	coro_fd*socket;
	coro_fd*master;
	coro_channel*pty_input;
	coro_channel*socket_output;
	coro_channel*events;
	coro_process*process;
	const telnetd_options*options;
	int master_fd;
	telnet_buffer input;
	telnet_buffer responses;
	telnet_buffer output;
	telnet_parser parser;
}telnet_session;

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

static int telnet_load_issue(telnetd_options*options){
	char*data=NULL;
	size_t length=0,used=0;
	if(!options->issue)return 0;
	if(!(data=malloc(4096))||!(options->issue_data=malloc(8192))){
		free(data);free(options->issue_data);options->issue_data=NULL;
		return ENOMEM;
	}
	if(net_read_file(options->issue,data,4096,&length)<0){
		free(options->issue_data);options->issue_data=NULL;free(data);
		return 0;
	}
	for(size_t i=0;i<length&&used<8192;i++){
		if(data[i]=='\n'&&(i==0||data[i-1]!='\r')&&used<8192)
			options->issue_data[used++]='\r';
		if(used>=8192)break;
		options->issue_data[used++]=(uint8_t)data[i];
		if((uint8_t)data[i]==TELNET_IAC&&used<8192)
			options->issue_data[used++]=TELNET_IAC;
	}
	options->issue_length=used;
	free(data);
	return 0;
}

enum telnet_event{
	TELNET_SOCKET_EOF,
	TELNET_SOCKET_ERROR,
	TELNET_PTY_EOF,
	TELNET_PTY_ERROR,
	TELNET_CHILD_EXIT,
};

static void telnet_event_send(telnet_session*s,enum telnet_event event){
	if(coro_channel_send(s->events,&event,CORO_NEVER)<0&&errno!=ECANCELED)
		net_perror("Telnet event");
}

static int telnet_send_buffer(coro_channel*channel,const telnet_buffer*buffer){
	telnet_chunk chunk;
	size_t done=0;
	while(done<buffer->length){
		size_t length=buffer->length-done;
		if(length>sizeof(chunk.data))length=sizeof(chunk.data);
		chunk.length=length;
		memcpy(chunk.data,buffer->data+buffer->offset+done,length);
		if(coro_channel_send(channel,&chunk,CORO_NEVER)<0)return -1;
		done+=length;
	}
	return 0;
}

static int telnet_socket_reader(void*arg){
	telnet_session*s=arg;
	uint8_t data[512];
	s->input.offset=s->input.length=0;
	s->responses.offset=s->responses.length=0;
	for(;;){
		ssize_t received=coro_read(s->socket,data,sizeof(data),CORO_NEVER);
		if(received<0){
			if(errno==ECANCELED)return 0;
			telnet_event_send(s,TELNET_SOCKET_ERROR);
			return -errno;
		}
		if(!received){
			if(s->parser.pending_cr){
				uint8_t cr='\r';
				(void)telnet_buffer_append(&s->input,&cr,1);
				s->parser.pending_cr=false;
			}
			if(s->input.length&&telnet_send_buffer(s->pty_input,&s->input)<0)
				return -errno;
			s->input.offset=s->input.length=0;
			telnet_event_send(s,TELNET_SOCKET_EOF);
			return 0;
		}
		s->input.offset=s->input.length=0;
		s->responses.offset=s->responses.length=0;
		if(!telnet_decode(&s->parser,&s->input,&s->responses,data,
			(size_t)received,s->master_fd)){
			telnet_event_send(s,TELNET_SOCKET_ERROR);
			return telnet_fail(ENOBUFS);
		}
		if(s->input.length&&telnet_send_buffer(s->pty_input,&s->input)<0)
			return -errno;
		if(s->responses.length&&
			telnet_send_buffer(s->socket_output,&s->responses)<0)
			return -errno;
		if(coro_checkpoint()<0)return -errno;
	}
}

static int telnet_pty_reader(void*arg){
	telnet_session*s=arg;
	uint8_t data[512];
	for(;;){
		ssize_t received=coro_read(s->master,data,sizeof(data),CORO_NEVER);
		if(received<0){
			if(errno==ECANCELED)return 0;
			telnet_event_send(s,TELNET_PTY_ERROR);
			return -errno;
		}
		if(!received){
			telnet_event_send(s,TELNET_PTY_EOF);
			return 0;
		}
		s->output.offset=s->output.length=0;
		if(!telnet_encode(&s->output,data,(size_t)received)){
			telnet_event_send(s,TELNET_PTY_ERROR);
			return telnet_fail(ENOBUFS);
		}
		if(telnet_send_buffer(s->socket_output,&s->output)<0)return -errno;
	}
}

static int telnet_pty_writer(void*arg){
	telnet_session*s=arg;
	telnet_chunk chunk;
	for(;;){
		if(coro_channel_receive(s->pty_input,&chunk,CORO_NEVER)<0){
			if(errno==ECANCELED)return 0;
			telnet_event_send(s,TELNET_PTY_ERROR);
			return -errno;
		}
		size_t committed=0;
		if(coro_write_all(s->master,chunk.data,chunk.length,CORO_NEVER,
			&committed)<0||committed!=chunk.length){
			telnet_event_send(s,TELNET_PTY_ERROR);
			return errno?telnet_fail(errno):telnet_fail(EIO);
		}
	}
}

static int telnet_socket_writer(void*arg){
	telnet_session*s=arg;
	telnet_chunk chunk;
	for(;;){
		if(coro_channel_receive(s->socket_output,&chunk,CORO_NEVER)<0){
			if(errno==ECANCELED)return 0;
			telnet_event_send(s,TELNET_SOCKET_ERROR);
			return -errno;
		}
		size_t committed=0;
		if(coro_write_all(s->socket,chunk.data,chunk.length,CORO_NEVER,
			&committed)<0||committed!=chunk.length){
			telnet_event_send(s,TELNET_SOCKET_ERROR);
			return errno?telnet_fail(errno):telnet_fail(EIO);
		}
	}
}

static int telnet_child_waiter(void*arg){
	telnet_session*s=arg;
	int status;
	int r=coro_process_wait(s->process,CORO_NEVER,&status);
	if(s->options->debug)net_error("session fd=%d child wait=%d status=0x%x errno=%d",coro_fd_number(s->socket),r,status,errno);
	if(r<0&&errno!=ECANCELED)return -errno;
	if(!r)telnet_event_send(s,TELNET_CHILD_EXIT);
	return 0;
}

static int telnet_relay(telnet_session*s){
	static const coro_options options={
		.name="telnet relay",.stack_size=TELNET_RELAY_STACK_SIZE,
		.run_cancelled=1,
	};
	coro_scope*scope=coro_scope_open(CORO_NEVER);
	int status=0;
	if(!scope||coro_spawn(scope,&options,telnet_socket_reader,s,NULL)<0||
	   coro_spawn(scope,&options,telnet_socket_writer,s,NULL)<0||
	   coro_spawn(scope,&options,telnet_pty_reader,s,NULL)<0||
	   coro_spawn(scope,&options,telnet_pty_writer,s,NULL)<0||
	   coro_spawn(scope,&options,telnet_child_waiter,s,NULL)<0)
		goto done;
	for(;;){
		enum telnet_event event;
		int r=coro_channel_receive(s->events,&event,CORO_NEVER);
		if(r<0){
			if(errno!=ECANCELED)status=1;
			break;
		}
		if(event==TELNET_CHILD_EXIT){
			if(s->options->debug)net_error("session fd=%d child exited",coro_fd_number(s->socket));
			if(s->options->close_on_exit)break;
		}else break;
	}
done:
	if(scope){
		coro_scope_cancel(scope);
		if(coro_scope_join(scope)<0)status=1;
		if(coro_scope_close(scope)<0)status=1;
	}
	return status;
}

static int telnet_session_task(void*arg);

typedef struct telnet_connection{
	int fd;
	coro_fd*socket;
	const telnetd_options*options;
	coro_channel*released;
}telnet_connection;

static int telnet_server_session(void*arg){
	(void)telnet_session_task(arg);
	return 0;
}

static int telnet_adopt_master(telnet_session*session){
	if(coro_fd_adopt(session->master_fd,&session->master)<0){
		close(session->master_fd);
		session->master_fd=-1;
		return -1;
	}
	session->master_fd=coro_fd_number(session->master);
	return 0;
}

static void telnet_close_master(telnet_session*session){
	if(session->master)coro_fd_close(session->master);
	else if(session->master_fd>=0)close(session->master_fd);
}

static int telnet_session_task(void*arg){
	static const uint8_t negotiation[]={
		TELNET_IAC,TELNET_WILL,TELOPT_ECHO,
		TELNET_IAC,TELNET_WILL,TELOPT_SGA,
		TELNET_IAC,TELNET_DO,TELOPT_SGA,
		TELNET_IAC,TELNET_DO,TELOPT_NAWS,
	};
	telnet_connection*connection=arg;
	coro_channel*released=connection->released;
	const telnetd_options*options=connection->options;
	telnet_session*session=calloc(1,sizeof(*session));
	int slave=-1,status=1;
	if(!session)goto done;
	session->options=options,session->master_fd=-1;
	if(connection->socket)session->socket=connection->socket;
	else if(coro_fd_adopt(connection->fd,&session->socket)<0){
		close(connection->fd);goto done;
	}
	if(options->debug)net_error("session fd=%d negotiated",coro_fd_number(session->socket));
	if(coro_write_all(session->socket,negotiation,sizeof(negotiation),CORO_NEVER,
	   NULL)<0){
		if(options->debug)net_perror("negotiate");
		goto done;
	}
	if(options->line_mode){
		uint8_t line[]={TELNET_IAC,TELNET_DO,TELOPT_LINEMODE};
		(void)coro_write_all(session->socket,line,sizeof(line),CORO_NEVER,NULL);
	}
	if(options->issue_length&&coro_write_all(session->socket,options->issue_data,
	   options->issue_length,CORO_NEVER,NULL)<0)goto done;
	if(options->debug)net_error("session fd=%d opening pty",coro_fd_number(session->socket));
	if(openpty(&session->master_fd,&slave,NULL,NULL,NULL)<0){
		net_perror("openpty");goto done;
	}
	if(options->debug)net_error("session fd=%d pty=%d",coro_fd_number(session->socket),session->master_fd);
	char*arguments[]={(char*)options->login,NULL};
	coro_process_options process={
		.path=options->login,.argv=arguments,.input=slave,.output=slave,
		.error=slave,.controlling_terminal=true,.deadline=CORO_NEVER,
	};
	if(coro_process_spawn(&process,&session->process)<0){
		net_perror("login process");goto done;
	}
	if(options->debug)net_error("session fd=%d login spawned",coro_fd_number(session->socket));
	close(slave);slave=-1;
	if(telnet_adopt_master(session)<0)goto done;
	session->pty_input=coro_channel_create(8,sizeof(telnet_chunk));
	session->socket_output=coro_channel_create(8,sizeof(telnet_chunk));
	session->events=coro_channel_create(8,sizeof(enum telnet_event));
	if(!session->pty_input||!session->socket_output||!session->events)goto done;
	if(options->debug)net_error("session fd=%d relaying",coro_fd_number(session->socket));
	status=telnet_relay(session);
	if(options->debug)net_error("session fd=%d relay status=%d errno=%d",coro_fd_number(session->socket),status,errno);
done:
	if(slave>=0)close(slave);
	if(session){
		if(session->process)coro_process_close(session->process);
		telnet_close_master(session);
		if(session->socket)coro_fd_close(session->socket);
		if(session->events)coro_channel_destroy(session->events);
		if(session->socket_output)coro_channel_destroy(session->socket_output);
		if(session->pty_input)coro_channel_destroy(session->pty_input);
		free(session);
	}
	free(connection);
	if(released){
		uint8_t token=0;
		(void)coro_channel_send(released,&token,CORO_NEVER);
	}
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
		fd=socket(address->ai_family,address->ai_socktype|SOCK_CLOEXEC,
			address->ai_protocol);
		if(fd<0){saved=errno;continue;}
		(void)setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
		if(bind(fd,address->ai_addr,address->ai_addrlen)==0&&
		   listen(fd,TELNET_LISTEN_BACKLOG)==0)break;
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
	int resolver_error;
	if(!options->reverse_lookup)return true;
	if(coro_nameinfo(address,length,host,sizeof(host),NULL,0,NI_NAMEREQD,
	   &resolver_error,CORO_NEVER)<0||resolver_error){
		if(options->debug)net_error("reverse lookup failed: %s",
			gai_strerror(resolver_error));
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

typedef struct telnet_server{
	int listener;
	const telnetd_options*options;
}telnet_server;

static int telnet_adopt_listener(telnet_server*server,coro_fd**listener){
	if(server->listener<0)return telnet_fail(EBADF);
	if(coro_fd_adopt(server->listener,listener)<0){
		int error=errno;
		close(server->listener);
		server->listener=-1;
		return telnet_fail(error);
	}
	server->listener=-1;
	return 0;
}

static int telnet_server_root(void*arg){
	static const coro_options session_options={
		.name="telnet session",.stack_size=TELNET_STACK_SIZE,.run_cancelled=1,
	};
	telnet_server*server=arg;
	coro_fd*listener=NULL;
	coro_channel*released=NULL;
	coro_scope*sessions=coro_scope_open(CORO_NEVER);
	unsigned active=0;
	int result=1;
	if(!sessions)goto done;
	released=coro_channel_create(TELNET_MAX_CLIENTS,sizeof(uint8_t));
	if(!released)goto done;
	if(telnet_adopt_listener(server,&listener)<0)goto done;
	for(;;){
		telnet_connection*connection=NULL;
		coro_fd*connected=NULL;
		struct sockaddr_storage peer={0};
		socklen_t peer_length=sizeof(peer);
		while(active>=TELNET_MAX_CLIENTS){
			uint8_t token;
			if(coro_channel_receive(released,&token,CORO_NEVER)<0){
				if(errno==ECANCELED)result=0;
				goto done;
			}
			active--;
		}
		if(coro_accept(listener,(struct sockaddr*)&peer,&peer_length,
		   CORO_NEVER,&connected)<0){
			if(server->options->debug)net_error("accept failed: %s",strerror(errno));
			if(errno==ECANCELED){result=0;break;}
			if(coro_sleep_until(coro_now()+10000000ULL)<0){
				if(errno==ECANCELED)result=0;
				break;
			}
			continue;
		}
		if(server->options->debug)net_error("accepted fd=%d",coro_fd_number(connected));
		if(!telnet_reverse_ok((struct sockaddr*)&peer,peer_length,server->options)){
			coro_fd_close(connected);continue;
		}
		if(!(connection=calloc(1,sizeof(*connection)))){
			coro_fd_close(connected);continue;
		}
		int connected_fd=coro_fd_number(connected);
		int one=1;
		if(server->options->keepalive)
			(void)setsockopt(connected_fd,SOL_SOCKET,SO_KEEPALIVE,
				&one,sizeof(one));
		connection->fd=connected_fd;
		connection->socket=connected;
		connection->options=server->options;
		connection->released=released;
		if(coro_spawn(sessions,&session_options,telnet_server_session,
		   connection,NULL)<0){
			if(server->options->debug)net_error("session spawn failed: %s",strerror(errno));
			coro_fd_close(connected);free(connection);
		}else active++;
	}
done:
	if(sessions){
		coro_scope_cancel(sessions);
		if(coro_scope_join(sessions)<0)result=1;
		if(coro_scope_close(sessions)<0)result=1;
	}
	if(released)coro_channel_destroy(released);
	if(server->listener>=0){
		close(server->listener);
		server->listener=-1;
	}
	if(listener)coro_fd_close(listener);
	return result?telnet_fail(errno):0;
}

#ifdef CONFIG_SELFTEST
int telnetd_test_master_cleanup(int master,int source,int*replacement,int*remaining){
	telnet_session*session=calloc(1,sizeof(*session));
	if(!session){close(master);return -1;}
	session->master_fd=master;
	int result=telnet_adopt_master(session),error=errno;
	*replacement=fcntl(source,F_DUPFD_CLOEXEC,master);
	telnet_close_master(session);
	*remaining=session->master_fd;
	free(session);
	errno=error;
	return result;
}

int telnetd_test_listener_cloexec(void){
	telnetd_options options={.bind="127.0.0.1:0",.port="0"};
	int fd=telnet_listener(&options);
	if(fd<0)return -1;
	int flags=fcntl(fd,F_GETFD);
	close(fd);
	return flags<0?-1:!!(flags&FD_CLOEXEC);
}

int telnetd_test_listener_cleanup(int listener,int*remaining){
	telnetd_options options={0};
	telnet_server server={.listener=listener,.options=&options};
	int result=telnet_server_root(&server);
	if(remaining)*remaining=server.listener;
	return result;
}
#endif

static int telnet_inetd_root(void*arg){
	telnet_connection*source=arg;
	telnet_connection*owned=calloc(1,sizeof(*owned));
	if(!owned)return -1;
	*owned=*source;
	return telnet_session_task(owned);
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
	if(telnet_load_issue(&options)){
		net_perror("issue file");
		return 1;
	}
	coro_config config={
		.poller="epoll",
		.max_tasks=TELNET_MAX_CLIENTS*TELNET_TASKS_PER_SESSION+1,
		.max_stack_bytes=TELNET_MAX_CLIENTS*TELNET_STACK_PER_SESSION+
			TELNET_STACK_SIZE,
		.stack_size=TELNET_STACK_SIZE,.processes=true,
	};
	if(options.inetd){
		telnet_connection connection={.fd=STDIN_FILENO,.options=&options};
		int result=coro_run(&config,telnet_inetd_root,&connection);
		free(options.issue_data);
		return result<0?1:result;
	}
	listener=telnet_listener(&options);
	if(listener<0){net_perror("listen");free(options.issue_data);return 1;}
	if(!options.foreground){
		daemonized=telnet_daemonize();
		if(daemonized<0){
			net_perror("fork");close(listener);free(options.issue_data);return 1;
		}
		if(daemonized>0){close(listener);free(options.issue_data);return 0;}
	}
	telnet_server server={.listener=listener,.options=&options};
	int result=coro_run(&config,telnet_server_root,&server);
	if(result<0)net_perror("telnetd");
	free(options.issue_data);
	return result<0?1:result;
}
