/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<arpa/inet.h>
#include<net/if.h>

int inet_pton(int family,const char*text,void*address){
	uint8_t bytes[4];
	const char*at=text;
	char*end;
	unsigned long value;
	if(family!=AF_INET){errno=EAFNOSUPPORT;return -1;}
	if(!text||!address)return 0;
	for(unsigned i=0;i<4;i++){
		if(!*at)return 0;
		errno=0;
		value=strtoul(at,&end,10);
		if(errno||end==at||value>255||(*end&&*end!='.'))return 0;
		bytes[i]=(uint8_t)value;
		if(i<3){if(*end!='.')return 0;at=end+1;}
		else if(*end)return 0;
	}
	memcpy(address,bytes,sizeof(bytes));
	return 1;
}

const char*inet_ntop(
	int family,const void*address,char*text,socklen_t length
){
	const uint8_t*bytes=address;
	int used;
	if(family!=AF_INET){errno=EAFNOSUPPORT;return NULL;}
	if(!address||!text){errno=EFAULT;return NULL;}
	used=snprintf(text,length,"%u.%u.%u.%u",
		bytes[0],bytes[1],bytes[2],bytes[3]);
	if(used<0||(socklen_t)used>=length){errno=ENOSPC;return NULL;}
	return text;
}

int inet_aton(const char*text,struct in_addr*address){
	return inet_pton(AF_INET,text,address)==1;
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
	int fd=socket(AF_INET,SOCK_DGRAM,0);
	if(fd<0)return 0;
	if(!name||strlen(name)>=IFNAMSIZ){close(fd);errno=ENODEV;return 0;}
	strlcpy(request.ifr_name,name,sizeof(request.ifr_name));
	if(ioctl(fd,SIOCGIFINDEX,&request)<0){close(fd);return 0;}
	close(fd);
	return (unsigned int)request.ifr_ifindex;
}

char*if_indextoname(unsigned int index,char*name){
	struct ifreq request={0};
	int fd;
	if(!name){errno=EFAULT;return NULL;}
	request.ifr_ifindex=(int)index;
	if((fd=socket(AF_INET,SOCK_DGRAM,0))<0)return NULL;
	if(ioctl(fd,SIOCGIFNAME,&request)<0){close(fd);return NULL;}
	strlcpy(name,request.ifr_name,IFNAMSIZ);
	close(fd);
	return name;
}

struct if_nameindex*if_nameindex(void){
	struct ifconf config={0};
	struct if_nameindex*result;
	struct ifreq*requests;
	int fd,count;
	if((fd=socket(AF_INET,SOCK_DGRAM,0))<0)return NULL;
	if(ioctl(fd,SIOCGIFCONF,&config)<0){close(fd);return NULL;}
	if(config.ifc_len<0){close(fd);errno=EIO;return NULL;}
	requests=malloc((size_t)config.ifc_len);
	if(config.ifc_len&&!requests){close(fd);return NULL;}
	config.ifc_buf=(char*)requests;
	if(ioctl(fd,SIOCGIFCONF,&config)<0){free(requests);close(fd);return NULL;}
	close(fd);
	count=config.ifc_len/(int)sizeof(*requests);
	result=calloc((size_t)count+1,sizeof(*result));
	if(!result){free(requests);return NULL;}
	for(int i=0;i<count;i++){
		result[i].if_index=if_nametoindex(requests[i].ifr_name);
		result[i].if_name=strdup(requests[i].ifr_name);
		if(!result[i].if_name){if_freenameindex(result);free(requests);return NULL;}
	}
	free(requests);
	return result;
}

void if_freenameindex(struct if_nameindex*names){
	if(!names)return;
	for(struct if_nameindex*at=names;at->if_index||at->if_name;at++)free(at->if_name);
	free(names);
}
