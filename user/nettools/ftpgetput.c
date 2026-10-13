/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"nettools.h"
#include<netdb.h>
#include<poll.h>
#include<sys/stat.h>

#define FTP_BUFFER_SIZE 4096
#define FTP_COPY_SIZE 16384

typedef struct ftp_options{
	const char*user;
	const char*password;
	const char*port;
	int family;
	bool resume;
	bool verbose;
}ftp_options;

typedef struct ftp_client{
	int control;
	struct sockaddr_storage peer;
	socklen_t peer_length;
	char input[FTP_BUFFER_SIZE];
	size_t input_offset;
	size_t input_length;
	char request[FTP_BUFFER_SIZE];
	char response[FTP_BUFFER_SIZE];
	ftp_options options;
}ftp_client;

static void ftpget_help(void){
	puts("Usage: ftpget [OPTION...] HOST [LOCAL_FILE] REMOTE_FILE\n"
	     "Download a file from an FTP server.\n\n"
	     "  -c, --continue          resume a previous transfer\n"
	     "  -v, --verbose           print FTP protocol messages\n"
	     "  -u, --username=USER     log in as USER (default anonymous)\n"
	     "  -p, --password=PASS     use PASS as the password\n"
	     "  -P, --port=PORT         connect to PORT (default 21)\n"
	     "  -4, --ipv4              resolve only IPv4 addresses\n"
	     "  -6, --ipv6              resolve only IPv6 addresses\n"
	     "  -V, --version           display version information and exit\n"
	     "  -h, --help              display this help and exit\n\n"
	     "Options may appear before or after operands. -- ends option parsing.");
}

static void ftpput_help(void){
	puts("Usage: ftpput [OPTION...] HOST [REMOTE_FILE] LOCAL_FILE\n"
	     "Upload a file to an FTP server.\n\n"
	     "  -v, --verbose           print FTP protocol messages\n"
	     "  -u, --username=USER     log in as USER (default anonymous)\n"
	     "  -p, --password=PASS     use PASS as the password\n"
	     "  -P, --port=PORT         connect to PORT (default 21)\n"
	     "  -4, --ipv4              resolve only IPv4 addresses\n"
	     "  -6, --ipv6              resolve only IPv6 addresses\n"
	     "  -V, --version           display version information and exit\n"
	     "  -h, --help              display this help and exit\n\n"
	     "Options may appear before or after operands. -- ends option parsing.");
}

static void ftp_version(void){
	printf("%s (AuxiliaryOS nettools)\n",net_program);
}

static int ftp_wait(int fd,short events){
	for(;;){
		struct pollfd descriptor={.fd=fd,.events=events};
		int ready=poll(&descriptor,1,-1);
		if(ready>0){
			if(descriptor.revents&POLLNVAL){errno=EBADF;return -1;}
			return descriptor.revents;
		}
		if(ready<0&&errno==EINTR)continue;
		return -1;
	}
}

static int ftp_send_all(int fd,const void*data,size_t length){
	const uint8_t*at=data;
	while(length){
		ssize_t sent=send(fd,at,length,MSG_NOSIGNAL);
		if(sent>0){at+=sent,length-=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			if(ftp_wait(fd,POLLOUT)<0)return -1;
			continue;
		}
		if(!sent)errno=EPIPE;
		return -1;
	}
	return 0;
}

static int ftp_connect(
	const char*host,const char*service,int family,
	struct sockaddr_storage*peer,socklen_t*peer_length
){
	struct addrinfo hints={
		.ai_family=family,.ai_socktype=SOCK_STREAM,.ai_protocol=IPPROTO_TCP,
	},*addresses=NULL;
	int lookup=getaddrinfo(host,service,&hints,&addresses),saved=EHOSTUNREACH;
	if(lookup){
		net_error("%s: %s",host,gai_strerror(lookup));
		return -1;
	}
	for(struct addrinfo*at=addresses;at;at=at->ai_next){
		int fd;
		if(at->ai_family!=AF_INET&&at->ai_family!=AF_INET6)continue;
		fd=socket(at->ai_family,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
		if(fd<0){saved=errno;continue;}
		if(connect(fd,at->ai_addr,at->ai_addrlen)==0){
			if(peer&&peer_length&&at->ai_addrlen<=sizeof(*peer)){
				memcpy(peer,at->ai_addr,at->ai_addrlen);
				*peer_length=at->ai_addrlen;
			}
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

static int ftp_read_line(ftp_client*client,char*line,size_t capacity){
	size_t used=0;
	bool overflow=false,invalid=false;
	if(capacity)line[0]=0;
	for(;;){
		if(client->input_offset==client->input_length){
			ssize_t got;
			do got=recv(client->control,client->input,sizeof(client->input),0);
			while(got<0&&errno==EINTR);
			if(got<=0){if(!got)errno=ECONNRESET;return -1;}
			client->input_offset=0;
			client->input_length=(size_t)got;
		}
		while(client->input_offset<client->input_length){
			char value=client->input[client->input_offset++];
			if(value=='\n'){
				while(used&&line[used-1]=='\r')used--;
				if(capacity)line[used]=0;
				if(overflow){errno=EOVERFLOW;return -1;}
				if(invalid){errno=EPROTO;return -1;}
				return 0;
			}
			if(!value)invalid=true;
			if(used+1<capacity)line[used++]=value;
			else overflow=true;
		}
	}
}

static bool ftp_code_prefix(const char*line,int*code){
	if(!isdigit((unsigned char)line[0])||!isdigit((unsigned char)line[1])||
	   !isdigit((unsigned char)line[2]))return false;
	*code=(line[0]-'0')*100+(line[1]-'0')*10+(line[2]-'0');
	return true;
}

static int ftp_response(ftp_client*client){
	int code=0,first=0;
	bool multiline=false;
	for(;;){
		if(ftp_read_line(client,client->response,sizeof(client->response))<0){
			net_perror("FTP response");return -1;
		}
		if(client->options.verbose)printf("<-- %s\n",client->response);
		if(!ftp_code_prefix(client->response,&code))continue;
		if(!first){
			if(client->response[3]!=' '&&client->response[3]!='-'){
				errno=EPROTO;
				net_error("malformed FTP response: %s",client->response);
				return -1;
			}
			first=code;
			multiline=client->response[3]=='-';
			if(!multiline)return code;
			continue;
		}
		if(multiline&&code==first&&client->response[3]==' ')return code;
	}
}

static bool ftp_safe_argument(const char*text){
	return text&&!strchr(text,'\r')&&!strchr(text,'\n');
}

static int ftp_command(ftp_client*client,const char*command,const char*argument){
	int length;
	if(!ftp_safe_argument(command)||(argument&&!ftp_safe_argument(argument))){
		errno=EINVAL;return -1;
	}
	length=argument?snprintf(client->request,sizeof(client->request),
		"%s %s\r\n",command,argument):
		snprintf(client->request,sizeof(client->request),"%s\r\n",command);
	if(length<0||(size_t)length>=sizeof(client->request)){errno=EOVERFLOW;return -1;}
	if(client->options.verbose){
		if(!strcmp(command,"PASS"))printf("--> PASS ****\n");
		else printf("--> %s%s%s\n",command,argument?" ":"",argument?:"");
	}
	if(ftp_send_all(client->control,client->request,(size_t)length)<0){
		net_perror("FTP command");return -1;
	}
	return ftp_response(client);
}

static int ftp_expect(ftp_client*client,const char*operation,int code,int wanted){
	if(code==wanted)return 0;
	if(code<0)return -1;
	net_error("%s failed: %s",operation,client->response);
	errno=EPROTO;
	return -1;
}

static int ftp_login(ftp_client*client){
	int code=ftp_response(client);
	if(ftp_expect(client,"server greeting",code,220)<0)return -1;
	code=ftp_command(client,"USER",client->options.user);
	if(code==331){
		code=ftp_command(client,"PASS",client->options.password);
		if(code!=230&&code!=202){
			net_error("login failed: %s",client->response);return -1;
		}
	}else if(code!=230){
		net_error("login failed: %s",client->response);return -1;
	}
	return ftp_expect(client,"binary mode",ftp_command(client,"TYPE","I"),200);
}

static int ftp_epsv_port(const char*response,uint16_t*port){
	const char*open=strchr(response,'('),*at;
	char delimiter,*end;
	unsigned long value;
	if(!open||!open[1])goto invalid;
	delimiter=open[1];
	if(open[2]!=delimiter||open[3]!=delimiter)goto invalid;
	at=open+4;
	errno=0;
	value=strtoul(at,&end,10);
	if(errno||end==at||value==0||value>UINT16_MAX||*end!=delimiter)goto invalid;
	*port=(uint16_t)value;
	return 0;
invalid:
	errno=EPROTO;
	return -1;
}

static int ftp_pasv_port(const char*response,uint16_t*port){
	const char*at=strchr(response,'(');
	uint32_t values[6];
	if(!at)goto invalid;
	at++;
	for(size_t i=0;i<NET_ARRAY_SIZE(values);i++){
		char*end;
		unsigned long value;
		while(*at==' ')at++;
		errno=0;
		value=strtoul(at,&end,10);
		if(errno||end==at||value>255)goto invalid;
		values[i]=(uint32_t)value;
		at=end;
		if(i+1<NET_ARRAY_SIZE(values)){
			if(*at!=',')goto invalid;
			at++;
		}
	}
	*port=(uint16_t)(values[4]*256U+values[5]);
	if(!*port)goto invalid;
	return 0;
invalid:
	errno=EPROTO;
	return -1;
}

static int ftp_data_connect(ftp_client*client){
	struct sockaddr_storage address=client->peer;
	uint16_t port;
	int code=ftp_command(client,"EPSV",NULL),fd;
	if(code==229){
		if(ftp_epsv_port(client->response,&port)<0){
			net_error("invalid EPSV response: %s",client->response);return -1;
		}
	}else{
		if(address.ss_family!=AF_INET){
			net_error("server rejected EPSV: %s",client->response);return -1;
		}
		code=ftp_command(client,"PASV",NULL);
		if(code!=227){net_error("server rejected PASV: %s",client->response);return -1;}
		if(ftp_pasv_port(client->response,&port)<0){
			net_error("invalid PASV response: %s",client->response);return -1;
		}
	}
	if(address.ss_family==AF_INET)
		((struct sockaddr_in*)&address)->sin_port=htons(port);
	else if(address.ss_family==AF_INET6)
		((struct sockaddr_in6*)&address)->sin6_port=htons(port);
	else {errno=EAFNOSUPPORT;return -1;}
	fd=socket(address.ss_family,SOCK_STREAM|SOCK_CLOEXEC,IPPROTO_TCP);
	if(fd<0)return -1;
	if(connect(fd,(const struct sockaddr*)&address,client->peer_length)<0){
		int saved=errno;close(fd);errno=saved;return -1;
	}
	return fd;
}

static int ftp_copy_download(int network,int local,uint64_t*total){
	uint8_t*buffer=malloc(FTP_COPY_SIZE);
	int status=-1;
	if(!buffer)return -1;
	for(;;){
		ssize_t got;
		do got=recv(network,buffer,FTP_COPY_SIZE,0);while(got<0&&errno==EINTR);
		if(got<0)break;
		if(!got){status=0;break;}
		for(size_t offset=0;offset<(size_t)got;){
			ssize_t put=write(local,buffer+offset,(size_t)got-offset);
			if(put>0){offset+=(size_t)put;continue;}
			if(put<0&&errno==EINTR)continue;
			if(!put)errno=EIO;
			goto done;
		}
		*total+=(uint64_t)got;
	}
done:
	free(buffer);
	return status;
}

static int ftp_copy_upload(int local,int network,uint64_t*total){
	uint8_t*buffer=malloc(FTP_COPY_SIZE);
	int status=-1;
	if(!buffer)return -1;
	for(;;){
		ssize_t got;
		do got=read(local,buffer,FTP_COPY_SIZE);while(got<0&&errno==EINTR);
		if(got<0)break;
		if(!got){status=0;break;}
		if(ftp_send_all(network,buffer,(size_t)got)<0)break;
		*total+=(uint64_t)got;
	}
	free(buffer);
	return status;
}

static int ftp_transfer_done(ftp_client*client){
	int code=ftp_response(client);
	if(code==226||code==250)return 0;
	if(code>=0)net_error("transfer failed: %s",client->response);
	return -1;
}

static int ftp_download(
	ftp_client*client,const char*local_path,const char*remote_path
){
	int data=-1,local=-1,code,status=1;
	off_t offset=0;
	uint64_t total=0;
	bool standard=!strcmp(local_path,"-");
	if(client->options.resume&&!standard){
		struct stat info;
		if(stat(local_path,&info)<0){
			if(errno!=ENOENT){net_perror(local_path);return 1;}
		}else if(info.st_size>0)offset=info.st_size;
	}
	if((data=ftp_data_connect(client))<0){net_perror("FTP data connection");goto done;}
	if(offset>0){
		char text[32];
		snprintf(text,sizeof(text),"%llu",(unsigned long long)offset);
		code=ftp_command(client,"REST",text);
		if(code!=350){net_error("server rejected restart: %s",client->response);goto done;}
	}
	code=ftp_command(client,"RETR",remote_path);
	if(code!=125&&code!=150){net_error("download failed: %s",client->response);goto done;}
	if(standard)local=STDOUT_FILENO;
	else local=open(local_path,O_WRONLY|O_CREAT|(offset?O_APPEND:O_TRUNC),0666);
	if(local<0){net_perror(local_path);goto done;}
	if(ftp_copy_download(data,local,&total)<0){net_perror(local_path);goto done;}
	close(data),data=-1;
	if(ftp_transfer_done(client)<0)goto done;
	if(client->options.verbose)
		printf("Received %llu bytes.\n",(unsigned long long)total);
	status=0;
done:
	if(local>=0&&local!=STDOUT_FILENO)close(local);
	if(data>=0)close(data);
	return status;
}

static int ftp_upload(
	ftp_client*client,const char*remote_path,const char*local_path
){
	int data=-1,local=-1,code,status=1;
	uint64_t total=0;
	if(!strcmp(local_path,"-"))local=STDIN_FILENO;
	else local=open(local_path,O_RDONLY|O_CLOEXEC);
	if(local<0){net_perror(local_path);return 1;}
	if((data=ftp_data_connect(client))<0){net_perror("FTP data connection");goto done;}
	code=ftp_command(client,"STOR",remote_path);
	if(code!=125&&code!=150){net_error("upload failed: %s",client->response);goto done;}
	if(ftp_copy_upload(local,data,&total)<0){net_perror(local_path);goto done;}
	(void)shutdown(data,SHUT_WR);
	close(data),data=-1;
	if(ftp_transfer_done(client)<0)goto done;
	if(client->options.verbose)
		printf("Sent %llu bytes.\n",(unsigned long long)total);
	status=0;
done:
	if(local>=0&&local!=STDIN_FILENO)close(local);
	if(data>=0)close(data);
	return status;
}

static int ftpgetput_run(int argc,char**argv,bool download){
	static const struct option long_options[]={
		{"continue",no_argument,NULL,'c'},
		{"verbose",no_argument,NULL,'v'},
		{"username",required_argument,NULL,'u'},
		{"password",required_argument,NULL,'p'},
		{"port",required_argument,NULL,'P'},
		{"ipv4",no_argument,NULL,'4'},
		{"ipv6",no_argument,NULL,'6'},
		{"version",no_argument,NULL,'V'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	static ftp_client client;
	const char*host,*first,*second;
	int option,status=1,operands;
	memzero(&client,sizeof(client));
	client.control=-1;
	client.options.user="anonymous";
	client.options.password="busybox";
	client.options.port="21";
	client.options.family=AF_UNSPEC;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"cvu:p:P:46Vh",long_options,NULL))!=-1){
		switch(option){
		case 'c':client.options.resume=true;break;
		case 'v':client.options.verbose=true;break;
		case 'u':client.options.user=optarg;break;
		case 'p':client.options.password=optarg;break;
		case 'P':client.options.port=optarg;break;
		case '4':
			if(client.options.family==AF_INET6){net_error("-4 and -6 are mutually exclusive");return 2;}
			client.options.family=AF_INET;break;
		case '6':
			if(client.options.family==AF_INET){net_error("-4 and -6 are mutually exclusive");return 2;}
			client.options.family=AF_INET6;break;
		case 'V':ftp_version();return 0;
		case 'h':if(download)ftpget_help();else ftpput_help();return 0;
		default:if(download)ftpget_help();else ftpput_help();return 2;
		}
	}
	if(!download&&client.options.resume){
		net_error("--continue is valid only for ftpget");return 2;
	}
	operands=argc-optind;
	if(operands!=2&&operands!=3){
		if(download)ftpget_help();else ftpput_help();
		return 2;
	}
	host=argv[optind++];
	first=argv[optind++];
	second=optind<argc?argv[optind]:first;
	if(!ftp_safe_argument(client.options.user)||
	   !ftp_safe_argument(client.options.password)||
	   !ftp_safe_argument(first)||!ftp_safe_argument(second)){
		net_error("arguments must not contain a newline");return 2;
	}
	client.control=ftp_connect(host,client.options.port,client.options.family,
		&client.peer,&client.peer_length);
	if(client.control<0){net_perror(host);return 1;}
	if(client.options.verbose){
		char address[NI_MAXHOST];
		if(getnameinfo((const struct sockaddr*)&client.peer,client.peer_length,
			address,sizeof(address),NULL,0,NI_NUMERICHOST)==0)
			printf("Connected to %s (%s).\n",host,address);
	}
	if(ftp_login(&client)<0)goto done;
	status=download?ftp_download(&client,operands==3?first:second,second):
		ftp_upload(&client,operands==3?first:second,second);
	(void)ftp_command(&client,"QUIT",NULL);
done:
	close(client.control);
	return status;
}

int ftpget_main(int argc,char**argv){return ftpgetput_run(argc,argv,true);}
int ftpput_main(int argc,char**argv){return ftpgetput_run(argc,argv,false);}
