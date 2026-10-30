/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>
#include"dhcpd.h"

#define CLIENT_STORE "/var/lib/netd/dhcp/clients"

static int path(char*out,size_t size,const dhcp_client*c){
	for(const char*p=c->link;*p;p++)
		if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||
		   (*p>='0'&&*p<='9')||*p=='_'||*p=='-'))return EINVAL;
	if(snprintf(out,size,CLIENT_STORE"/%s.json",c->link)>=(int)size)
		return ENAMETOOLONG;
	return 0;
}

static int mkdirs(void){
	if(mkdir("/var/lib/netd",0700)<0&&errno!=EEXIST)return errno;
	if(mkdir("/var/lib/netd/dhcp",0700)<0&&errno!=EEXIST)return errno;
	if(mkdir(CLIENT_STORE,0700)<0&&errno!=EEXIST)return errno;
	return 0;
}

int dhcp_lease_save(const dhcp_client*c){
	char file[NETD_PATH_MAX],*text;
	cJSON*json=cJSON_CreateObject();
	struct timespec wall;
	size_t length;
	int r;
	if(!json)return ENOMEM;
	cJSON_AddNumberToObject(json,"version",1);
	cJSON_AddStringToObject(json,"link",c->link);
	cJSON_AddStringToObject(json,"address",c->lease.address);
	cJSON_AddNumberToObject(json,"prefix",c->lease.prefix);
	cJSON_AddStringToObject(json,"server",c->lease.server);
	cJSON_AddBoolToObject(json,"infinite",c->lease.infinite);
	if(clock_gettime(CLOCK_REALTIME,&wall)==0)
		cJSON_AddNumberToObject(json,"acquired_wall_ms",
			(double)wall.tv_sec*1000+(double)wall.tv_nsec/1000000);
	if(!c->lease.infinite&&c->lease.expire_ms>c->lease.acquired_ms)
		cJSON_AddNumberToObject(json,"duration_ms",
			(double)(c->lease.expire_ms-c->lease.acquired_ms));
	text=net_json_print(json,&length);
	cJSON_Delete(json);
	if(!text)return ENOMEM;
	if((r=mkdirs())){free(text);return r;}
	if((r=path(file,sizeof(file),c))){free(text);return r;}
	if(net_write_atomic(file,text,length,0600)<0)r=errno;
	free(text);
	return r;
}

int dhcp_lease_load(dhcp_client*c){
	char file[NETD_PATH_MAX],*buffer;
	cJSON*json,*item;
	uint32_t address;
	size_t length;
	int r;
	if((r=path(file,sizeof(file),c)))return r;
	if(!(buffer=malloc(65536)))return ENOMEM;
	if(net_read_regular(file,buffer,65535,&length)<0){r=errno;goto done_buffer;}
	buffer[length]=0;
	if(!(json=net_json_load(buffer,length))){r=EINVAL;goto done_buffer;}
	if(net_json_int(json,"version",0,0,INT_MAX)!=1){r=EINVAL;goto done;}
	item=cJSON_GetObjectItemCaseSensitive(json,"address");
	if(!cJSON_IsString(item)||inet_pton(AF_INET,item->valuestring,
		&address)!=1){r=EINVAL;goto done;}
	c->lease.address_raw=ntohl(address);
	strlcpy(c->lease.address,item->valuestring,sizeof(c->lease.address));
	c->lease.prefix=(unsigned)net_json_int(json,"prefix",0,0,32);
	if(!c->lease.prefix){r=EINVAL;goto done;}
	item=cJSON_GetObjectItemCaseSensitive(json,"server");
	if(cJSON_IsString(item))strlcpy(c->lease.server,item->valuestring,
		sizeof(c->lease.server));
	c->lease.infinite=net_json_bool(json,"infinite",false);
	c->lease_valid=false;
	r=0;
done:
	cJSON_Delete(json);
done_buffer:
	free(buffer);
	return r;
}

int dhcp_lease_clear(const dhcp_client*c){
	char file[NETD_PATH_MAX];
	int r;
	if((r=path(file,sizeof(file),c)))return r;
	return unlink(file)<0&&errno!=ENOENT?errno:0;
}
