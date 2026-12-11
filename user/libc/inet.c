/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<errno.h>
#include<ctype.h>
#include<fcntl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<arpa/inet.h>
#include<net/if.h>

const struct in6_addr in6addr_any=IN6ADDR_ANY_INIT;
const struct in6_addr in6addr_loopback=IN6ADDR_LOOPBACK_INIT;

static int inet_control_socket(void){
	return socket(AF_UNIX,SOCK_DGRAM,0);
}

static int inet_pton4(const char*text,uint8_t bytes[4]){
	const char*at=text;
	if(!text||!bytes)return 0;
	for(unsigned i=0;i<4;i++){
		unsigned value=0,digits=0;
		if(*at<'0'||*at>'9')return 0;
		if(*at=='0'&&at[1]>='0'&&at[1]<='9')return 0;
		while(*at>='0'&&*at<='9'){
			if(++digits>3)return 0;
			value=value*10U+(unsigned)(*at++-'0');
		}
		if(value>255)return 0;
		bytes[i]=(uint8_t)value;
		if(i<3){if(*at!='.')return 0;at++;}
		else if(*at)return 0;
	}
	return 1;
}

static int inet_hex_value(char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static int inet_pton6(const char*text,uint8_t result[16]){
	uint8_t bytes[16]={0};
	const char*at=text;
	size_t used=0;
	int compress=-1;
	if(!text||!result)return 0;
	if(*at==':'){
		if(at[1]!=':')return 0;
		compress=0,at+=2;
	}
	while(*at){
		const char*token=at;
		unsigned value=0,digits=0;
		int digit;
		while((digit=inet_hex_value(*at))>=0){
			if(++digits>4)return 0;
			value=(value<<4)|(unsigned)digit;
			at++;
		}
		if(*at=='.'){
			if(used>12||!inet_pton4(token,bytes+used))return 0;
			used+=4;
			at=token+strlen(token);
			break;
		}
		if(!digits||used>14)return 0;
		bytes[used++]=(uint8_t)(value>>8);
		bytes[used++]=(uint8_t)value;
		if(!*at)break;
		if(*at!=':')return 0;
		at++;
		if(*at==':'){
			if(compress>=0)return 0;
			compress=(int)used,at++;
			if(!*at)break;
		}else if(!*at)return 0;
	}
	if(compress>=0){
		size_t start=(size_t)compress;
		if(used>=sizeof(bytes))return 0;
		memmove(bytes+sizeof(bytes)-(used-start),bytes+start,used-start);
		memset(bytes+start,0,sizeof(bytes)-used);
	}else if(used!=sizeof(bytes))return 0;
	memcpy(result,bytes,sizeof(bytes));
	return 1;
}

int inet_pton(int family,const char*text,void*address){
	uint8_t bytes[16];
	int saved=errno,result;
	if(family!=AF_INET&&family!=AF_INET6){errno=EAFNOSUPPORT;return -1;}
	if(!text||!address){errno=saved;return 0;}
	result=family==AF_INET?inet_pton4(text,bytes):inet_pton6(text,bytes);
	if(result)memcpy(address,bytes,family==AF_INET?4:16);
	errno=saved;
	return result;
}

static const char*inet_ntop6(
	const struct in6_addr*address,char*text,socklen_t length
){
	uint16_t words[8];
	char buffer[INET6_ADDRSTRLEN],*out=buffer;
	size_t best_start=8,best_length=0;
	for(size_t i=0;i<8;i++)
		words[i]=((uint16_t)address->s6_addr[i*2]<<8)|address->s6_addr[i*2+1];
	if(IN6_IS_ADDR_V4MAPPED(address)||IN6_IS_ADDR_V4COMPAT(address)){
		int used=snprintf(
			buffer,sizeof(buffer),"%s%u.%u.%u.%u",
			IN6_IS_ADDR_V4MAPPED(address)?"::ffff:":"::",
			address->s6_addr[12],address->s6_addr[13],
			address->s6_addr[14],address->s6_addr[15]
		);
		if(used<0||(socklen_t)used>=length){errno=ENOSPC;return NULL;}
		memcpy(text,buffer,(size_t)used+1);
		return text;
	}
	for(size_t i=0;i<8;){
		size_t start=i;
		while(i<8&&!words[i])i++;
		if(i-start>best_length&&i-start>=2)
			best_start=start,best_length=i-start;
		if(i==start)i++;
	}
	for(size_t i=0;i<8;){
		if(i==best_start){
			*out++=':',*out++=':';
			i+=best_length;
			continue;
		}
		if(i&&i!=best_start+best_length)*out++=':';
		int used=snprintf(out,(size_t)(buffer+sizeof(buffer)-out),"%x",words[i]);
		if(used<0){errno=ENOSPC;return NULL;}
		out+=used,i++;
	}
	*out=0;
	if((socklen_t)(out-buffer)>=length){errno=ENOSPC;return NULL;}
	memcpy(text,buffer,(size_t)(out-buffer)+1);
	return text;
}

const char*inet_ntop(
	int family,const void*address,char*text,socklen_t length
){
	const uint8_t*bytes=address;
	char buffer[INET_ADDRSTRLEN];
	int used;
	if(family!=AF_INET&&family!=AF_INET6){errno=EAFNOSUPPORT;return NULL;}
	if(!address||!text){errno=EFAULT;return NULL;}
	if(family==AF_INET6)return inet_ntop6(address,text,length);
	used=snprintf(buffer,sizeof(buffer),"%u.%u.%u.%u",
		bytes[0],bytes[1],bytes[2],bytes[3]);
	if(used<0||(socklen_t)used>=length){errno=ENOSPC;return NULL;}
	memcpy(text,buffer,(size_t)used+1);
	return text;
}

static int inet_legacy_digit(char value,unsigned base){
	unsigned digit;
	if(value>='0'&&value<='9')digit=(unsigned)(value-'0');
	else if(value>='a'&&value<='f')digit=(unsigned)(value-'a'+10);
	else if(value>='A'&&value<='F')digit=(unsigned)(value-'A'+10);
	else return -1;
	return digit<base?(int)digit:-1;
}

static int inet_legacy_part(const char**text,uint32_t*result){
	const char*at=*text;
	uint32_t value=0;
	unsigned base=10,digits=0;
	if(*at=='0'){
		base=8;
		if(at[1]=='x'||at[1]=='X')base=16,at+=2;
	}
	while(*at){
		int digit=inet_legacy_digit(*at,base);
		if(digit<0)break;
		if(value>(UINT32_MAX-(uint32_t)digit)/base)return 0;
		value=value*base+(uint32_t)digit;
		at++,digits++;
	}
	if(!digits)return 0;
	*text=at,*result=value;
	return 1;
}

int inet_aton(const char*text,struct in_addr*address){
	uint32_t parts[4],host;
	const char*at=text;
	unsigned count=0;
	int saved=errno;
	if(!text||!address)return 0;
	for(;;){
		if(count>=4||!inet_legacy_part(&at,&parts[count++])){
			errno=saved;
			return 0;
		}
		if(*at!='.')break;
		at++;
	}
	while(*at==' '||*at=='\t'||*at=='\n'||*at=='\r'||*at=='\f'||*at=='\v')at++;
	if(*at){errno=saved;return 0;}
	switch(count){
		case 1:host=parts[0];break;
		case 2:
			if(parts[0]>0xffU||parts[1]>0xffffffU){errno=saved;return 0;}
			host=(parts[0]<<24)|parts[1];
			break;
		case 3:
			if(parts[0]>0xffU||parts[1]>0xffU||parts[2]>0xffffU){
				errno=saved;
				return 0;
			}
			host=(parts[0]<<24)|(parts[1]<<16)|parts[2];
			break;
		case 4:
			if(parts[0]>0xffU||parts[1]>0xffU||parts[2]>0xffU||
			   parts[3]>0xffU){errno=saved;return 0;}
			host=(parts[0]<<24)|(parts[1]<<16)|(parts[2]<<8)|parts[3];
			break;
		default:errno=saved;return 0;
	}
	address->s_addr=htonl(host);
	errno=saved;
	return 1;
}

in_addr_t inet_addr(const char*text){
	struct in_addr address;
	return inet_aton(text,&address)?address.s_addr:INADDR_NONE;
}

char*inet_ntoa(struct in_addr address){
	static char text[INET_ADDRSTRLEN];
	return inet_ntop(AF_INET,&address,text,sizeof(text))?text:NULL;
}

unsigned int if_nametoindex(const char*name){
	struct ifreq request={0};
	int saved=errno;
	int fd=inet_control_socket();
	if(fd<0)return 0;
	if(!name||strlen(name)>=IFNAMSIZ){close(fd);errno=ENODEV;return 0;}
	strlcpy(request.ifr_name,name,sizeof(request.ifr_name));
	if(ioctl(fd,SIOCGIFINDEX,&request)<0){
		int saved=errno;
		close(fd);
		errno=saved;
		return 0;
	}
	close(fd);
	errno=saved;
	return (unsigned int)request.ifr_ifindex;
}

char*if_indextoname(unsigned int index,char*name){
	struct ifreq request={0};
	int fd;
	if(!name){errno=EFAULT;return NULL;}
	request.ifr_ifindex=(int)index;
	if((fd=inet_control_socket())<0)return NULL;
	if(ioctl(fd,SIOCGIFNAME,&request)<0){
		int saved=errno;
		close(fd);
		if(saved==EINVAL||saved==ENODEV)errno=ENXIO;
		else errno=saved;
		return NULL;
	}
	strlcpy(name,request.ifr_name,IFNAMSIZ);
	close(fd);
	return name;
}

static const char linux_net_dev_header[]=
	"Inter-|   Receive                                                |  Transmit\n"
	" face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n";

static char*if_nameindex_read_proc(void){
	char*buffer;
	size_t capacity=4096,used=0;
	int fd;
	if((fd=open("/proc/net/dev",O_RDONLY))<0)return NULL;
	if(!(buffer=malloc(capacity+1))){
		int saved=errno;
		close(fd),errno=saved;
		return NULL;
	}
	for(;;){
		ssize_t length;
		if(used==capacity){
			char*resized;
			if(capacity>SIZE_MAX/2-1){
				free(buffer),close(fd);
				errno=EOVERFLOW;
				return NULL;
			}
			capacity*=2;
			if(!(resized=realloc(buffer,capacity+1))){
				int saved=errno;
				free(buffer),close(fd),errno=saved;
				return NULL;
			}
			buffer=resized;
		}
		length=read(fd,buffer+used,capacity-used);
		if(length<0){
			int saved=errno;
			if(saved==EINTR)continue;
			free(buffer),close(fd),errno=saved;
			return NULL;
		}
		if(!length)break;
		used+=(size_t)length;
	}
	close(fd);
	buffer[used]=0;
	if(used<sizeof(linux_net_dev_header)-1||
	   memcmp(buffer,linux_net_dev_header,sizeof(linux_net_dev_header)-1)!=0){
		free(buffer);
		errno=EINVAL;
		return NULL;
	}
	return buffer;
}

struct if_nameindex*if_nameindex(void){
	struct if_nameindex*result;
	char*buffer,*line;
	size_t capacity=8,used=0;
	if(!(buffer=if_nameindex_read_proc()))return NULL;
	if(!(result=calloc(capacity+1,sizeof(*result)))){
		free(buffer);
		return NULL;
	}
	for(line=buffer+sizeof(linux_net_dev_header)-1;line&&*line;){
		char*colon,*end,*next=strchr(line,'\n');
		unsigned index;
		if(next)*next++=0;
		if(!(colon=strchr(line,':'))){line=next;continue;}
		*colon=0;
		while(*line&&isspace((unsigned char)*line))line++;
		end=colon;
		while(end>line&&isspace((unsigned char)end[-1]))end--;
		*end=0;
		if(!*line||strlen(line)>=IFNAMSIZ){line=next;continue;}
		index=if_nametoindex(line);
		if(!index){
			if(errno==ENODEV||errno==ENXIO){line=next;continue;}
			goto fail;
		}
		if(used==capacity){
			struct if_nameindex*resized;
			size_t next_capacity;
			if(capacity>(SIZE_MAX/sizeof(*result)-1)/2){
				errno=EOVERFLOW;
				goto fail;
			}
			next_capacity=capacity*2;
			resized=realloc(result,(next_capacity+1)*sizeof(*result));
			if(!resized)goto fail;
			memset(
				resized+capacity,0,
				(next_capacity+1-capacity)*sizeof(*result)
			);
			result=resized,capacity=next_capacity;
		}
		result[used].if_index=index;
		if(!(result[used].if_name=strdup(line)))goto fail;
		used++;
		line=next;
	}
	free(buffer);
	return result;
	fail:{
		int saved=errno;
		free(buffer);
		if_freenameindex(result);
		errno=saved;
		return NULL;
	}
}

void if_freenameindex(struct if_nameindex*names){
	if(!names)return;
	for(struct if_nameindex*at=names;at->if_index||at->if_name;at++)free(at->if_name);
	free(names);
}
