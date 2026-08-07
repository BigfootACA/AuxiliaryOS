/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"

const char *net_program="nettools";

const char *net_basename(const char *path){
	const char *at;
	if(!path||!*path)return path?:"";
	at=strrchr(path,'/');
	return at?at+1:path;
}

void net_error(const char *fmt,...){
	va_list va;
	char *message=NULL;
	int length;
	va_start(va,fmt);
	length=(int)vasprintf(&message,fmt,va);
	va_end(va);
	if(length<0||!message)return;
	write(STDERR_FILENO,net_program,strlen(net_program));
	write(STDERR_FILENO,": ",2);
	write(STDERR_FILENO,message,(size_t)length);
	write(STDERR_FILENO,"\n",1);
	free(message);
}

void net_perror(const char *path){
	int saved=errno;
	if(path)net_error("%s: %s",path,strerror(saved));
	else net_error("%s",strerror(saved));
}

int net_open_admin(void){
	return socket(AF_INET,SOCK_DGRAM,0);
}

int net_parse_ipv4(const char *text,uint32_t *address){
	if(!text||inet_pton(AF_INET,text,address)!=1){errno=EINVAL;return -1;}
	return 0;
}

int net_parse_prefix(const char *text,uint32_t *mask,unsigned *prefix){
	char *slash;
	uint32_t value;
	unsigned bits;
	if(!text||!*text){errno=EINVAL;return -1;}
	slash=strchr(text,'/');
	if(slash){
		char copy[32];
		if((size_t)(slash-text)>=sizeof(copy)){errno=EINVAL;return -1;}
		memcpy(copy,text,(size_t)(slash-text));
		copy[slash-text]=0;
		if(net_parse_ipv4(copy,&value)<0)return -1;
		if(!net_parse_u32(slash+1,&bits,10)||bits>32){errno=EINVAL;return -1;}
		value=bits==0?0:htonl(0xffffffffU<<(32-bits));
	}else{
		if(net_parse_ipv4(text,&value)==0){
			uint32_t host=ntohl(value),m=host,b=0;
			for(unsigned i=0;i<32;i++){
				if(m&(0x80000000U>>i)){if(b){errno=EINVAL;return -1;}bits=i+1;}
				else b=1;
			}
			if(!host)bits=0;
			value=htonl(host);
		}else{
			if(!net_parse_u32(text,&bits,10)||bits>32){errno=EINVAL;return -1;}
			value=bits==0?0:htonl(0xffffffffU<<(32-bits));
		}
	}
	if(mask)*mask=value;
	if(prefix)*prefix=bits;
	return 0;
}

const char *net_ipv4(uint32_t address,char *text,size_t length){
	return inet_ntop(AF_INET,&address,text,(socklen_t)length);
}

void net_mac(const uint8_t *address,size_t length,char *text,size_t size){
	if(!address||length<6||size<18){if(size)text[0]=0;return;}
	snprintf(text,size,"%02x:%02x:%02x:%02x:%02x:%02x",
		address[0],address[1],address[2],address[3],address[4],address[5]);
}

int net_read_file(const char *path,char *buffer,size_t capacity,size_t *length){
	int fd;
	size_t used=0;
	if(!buffer||capacity<2){errno=EINVAL;return -1;}
	fd=open(path,O_RDONLY);
	if(fd<0)return -1;
	while(used+1<capacity){
		ssize_t got=read(fd,buffer+used,capacity-used-1);
		if(got<0&&errno==EINTR)continue;
		if(got<0){close(fd);return -1;}
		if(!got)break;
		used+=(size_t)got;
	}
	buffer[used]=0;
	close(fd);
	if(length)*length=used;
	return 0;
}

int net_get_names(struct if_nameindex **names){
	struct if_nameindex *list;
	if(!names){errno=EINVAL;return -1;}
	list=if_nameindex();
	if(!list)return -1;
	*names=list;
	return 0;
}

void net_free_names(struct if_nameindex *names){if_freenameindex(names);}

int net_get_flags(int fd,const char *name,short *flags){
	struct ifreq request={0};
	if(!name||!flags){errno=EINVAL;return -1;}
	strlcpy(request.ifr_name,name,sizeof(request.ifr_name));
	if(ioctl(fd,SIOCGIFFLAGS,&request)<0)return -1;
	*flags=request.ifr_flags;
	return 0;
}

int net_set_flags(int fd,const char *name,short flags){
	struct ifreq request={0};
	strlcpy(request.ifr_name,name,sizeof(request.ifr_name));
	request.ifr_flags=flags;
	return ioctl(fd,SIOCSIFFLAGS,&request);
}

int net_get_addr(int fd,unsigned long action,const char *name,uint32_t *address){
	struct ifreq request={0};
	if(!address){errno=EINVAL;return -1;}
	strlcpy(request.ifr_name,name,sizeof(request.ifr_name));
	if(ioctl(fd,action,&request)<0)return -1;
	if(request.ifr_addr.sa_family!=AF_INET){errno=EAFNOSUPPORT;return -1;}
	memcpy(address,request.ifr_addr.sa_data+2,sizeof(*address));
	return 0;
}

int net_set_addr(int fd,unsigned long action,const char *name,uint32_t address){
	struct ifreq request={0};
	struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=address}};
	strlcpy(request.ifr_name,name,sizeof(request.ifr_name));
	memcpy(&request.ifr_addr,&in,sizeof(in));
	return ioctl(fd,action,&request);
}

int net_get_ifreq(int fd,unsigned long action,const char *name,struct ifreq *request){
	if(!request||!name){errno=EINVAL;return -1;}
	memzero(request,sizeof(*request));
	strlcpy(request->ifr_name,name,sizeof(request->ifr_name));
	return ioctl(fd,action,request);
}

int net_parse_mac(const char *text,uint8_t *address){
	const char *at=text;
	if(!text||!address){errno=EINVAL;return -1;}
	for(unsigned i=0;i<6;i++){
		unsigned value=0,digits=0;
		while(*at&&*at!=':'){
			unsigned digit;
			if(digits>=2){errno=EINVAL;return -1;}
			if(*at>='0'&&*at<='9')digit=(unsigned)(*at-'0');
			else if(*at>='a'&&*at<='f')digit=(unsigned)(*at-'a'+10);
			else if(*at>='A'&&*at<='F')digit=(unsigned)(*at-'A'+10);
			else {errno=EINVAL;return -1;}
			value=value*16+digit;digits++;at++;
		}
		if(!digits){errno=EINVAL;return -1;}
		address[i]=(uint8_t)value;
		if(i<5){if(*at!=':'){errno=EINVAL;return -1;}at++;}
	}
	if(*at){errno=EINVAL;return -1;}
	return 0;
}

int net_parse_u32(const char *text,uint32_t *value,int base){
	unsigned long parsed;
	char *end;
	if(!text||!*text||*text=='-'){errno=EINVAL;return 0;}
	errno=0;parsed=strtoul(text,&end,base);
	if(errno||*end||parsed>0xffffffffUL){errno=EINVAL;return 0;}
	if(value)*value=(uint32_t)parsed;
	return 1;
}

void net_reset_getopt(void){optind=1;optreset=1;opterr=0;}
