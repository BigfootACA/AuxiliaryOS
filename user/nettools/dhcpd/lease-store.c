/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>
#include"dhcpd.h"

#define STORE_ROOT "/var/lib/netd"
#define DHCP_STORE STORE_ROOT "/dhcp"
#define CLIENT_STORE DHCP_STORE "/clients"
#define LEASE_VERSION 2

static int path(char*out,size_t size,const dhcp_client*c){
	for(const char*p=c->link;*p;p++)
		if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||
		   (*p>='0'&&*p<='9')||*p=='_'||*p=='-'))return EINVAL;
	if(!c->link[0]||snprintf(out,size,CLIENT_STORE"/%s.json",c->link)>=
	   (int)size)return EINVAL;
	return 0;
}

static int mkdir_one(const char*path,mode_t mode){
	if(mkdir(path,mode)<0&&errno!=EEXIST)return errno;
	return 0;
}

/*
 * Only the daemon-owned tree is created or touched from here on; root
 * prepares it once and never resolves anything below it, so a daemon
 * cannot redirect a privileged operation through a planted symlink.
 */
static int mkdirs(void){
	int r;
	if((r=mkdir_one("/var/lib",0755))||
	   (r=mkdir_one(STORE_ROOT,0711))||
	   (r=mkdir_one(DHCP_STORE,0700))||
	   (r=mkdir_one(CLIENT_STORE,0700)))return r;
	return 0;
}

static int root_open_dir(const char*path){
	return open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
}

static int root_search_only(const char*path){
	int fd,r;
	if((fd=root_open_dir(path))<0)return errno;
	r=fchmod(fd,0711);
	{int saved=errno;close(fd);errno=saved;}
	return r<0?errno:0;
}

static int root_own_tree(const char*path){
	int fd,r;
	if((fd=root_open_dir(path))<0)return errno;
	r=fchown(fd,NETD_DHCP_UID,NETD_DHCP_GID);
	if(!r)r=fchmod(fd,0700);
	{int saved=errno;close(fd);errno=saved;}
	return r<0?errno:0;
}

/*
 * Root prepares only the daemon's own directory and never opens or
 * chowns anything inside it; clients/ is created by the daemon after it
 * drops privileges.
 */
int dhcpd_store_prepare(void){
	int r;
	if((r=mkdir_one("/var/lib",0755))||
	   (r=mkdir_one(STORE_ROOT,0711))||
	   (r=mkdir_one(DHCP_STORE,0700)))return r;
	if((r=root_search_only(STORE_ROOT)))return r;
	if((r=root_own_tree(DHCP_STORE)))return r;
	return 0;
}

static int wall_ms(uint64_t*value){
	struct timespec wall;
	if(clock_gettime(CLOCK_REALTIME,&wall)<0)return errno;
	if(wall.tv_sec<0)return EINVAL;
	*value=(uint64_t)wall.tv_sec*1000U+(uint64_t)wall.tv_nsec/1000000U;
	return 0;
}

static void format_v4(uint32_t address,char*out,size_t size){
	snprintf(out,size,"%u.%u.%u.%u",address>>24,(address>>16)&255,
		(address>>8)&255,address&255);
}

static int read_v4(const cJSON*json,const char*name,uint32_t*address){
	const cJSON*item=cJSON_GetObjectItemCaseSensitive(json,name);
	uint32_t value;
	if(!cJSON_IsString(item)||inet_pton(AF_INET,item->valuestring,
		&value)!=1||!dhcp_address_unicast(ntohl(value)))return EINVAL;
	*address=ntohl(value);
	return 0;
}

int dhcp_lease_save(const dhcp_client*c){
	char file[NETD_PATH_MAX],*text;
	cJSON*json;
	uint64_t now=net_now_ms(),wall=0,elapsed,acquired_wall,duration=0;
	size_t length;
	int r;
	if(!c->lease_valid||!dhcp_address_usable(c->lease.address_raw,
	   c->lease.prefix)||!dhcp_address_unicast(c->lease.server_raw))return EINVAL;
	if(now<c->lease.acquired_ms)return EINVAL;
	if((r=wall_ms(&wall)))return r;
	elapsed=now-c->lease.acquired_ms;
	acquired_wall=wall>=elapsed?wall-elapsed:0;
	if(!c->lease.infinite){
		if(c->lease.renew_ms<=c->lease.acquired_ms||
		   c->lease.rebind_ms<=c->lease.renew_ms||
		   c->lease.expire_ms<=c->lease.rebind_ms)return EINVAL;
		duration=c->lease.expire_ms-c->lease.acquired_ms;
		if(duration>DHCPD_LEASE_MAX_MS)return EINVAL;
	}
	if(!(json=cJSON_CreateObject()))return ENOMEM;
	cJSON_AddNumberToObject(json,"version",LEASE_VERSION);
	cJSON_AddStringToObject(json,"link",c->link);
	cJSON_AddStringToObject(json,"address",c->lease.address);
	cJSON_AddNumberToObject(json,"prefix",c->lease.prefix);
	cJSON_AddStringToObject(json,"server",c->lease.server);
	cJSON_AddBoolToObject(json,"infinite",c->lease.infinite);
	cJSON_AddNumberToObject(json,"acquired_wall_ms",
		(double)acquired_wall);
	if(!c->lease.infinite){
		cJSON_AddNumberToObject(json,"duration_ms",(double)duration);
		cJSON_AddNumberToObject(json,"renew_after_ms",
			(double)(c->lease.renew_ms-c->lease.acquired_ms));
		cJSON_AddNumberToObject(json,"rebind_after_ms",
			(double)(c->lease.rebind_ms-c->lease.acquired_ms));
	}
	text=net_json_print(json,&length);
	cJSON_Delete(json);
	if(!text)return ENOMEM;
	if((r=mkdirs())||(r=path(file,sizeof(file),c))){
		free(text);return r;
	}
	if(net_write_atomic(file,text,length,0600)<0)r=errno;
	free(text);
	return r;
}

int dhcp_lease_restore(dhcp_client*c,const char*buffer,size_t length,
	uint64_t wall,uint64_t now){
	const cJSON*infinite;
	dhcp_lease*lease;
	uint32_t address,server;
	int64_t acquired,duration=0,renew=0,rebind=0;
	uint64_t elapsed,remaining,renew_left,rebind_left;
	int prefix;
	int r;
	cJSON*json=net_json_load(buffer,length);
	if(!json)return EINVAL;
	if(!(lease=malloc(sizeof(*lease)))){r=ENOMEM;goto out;}
	memset(lease,0,sizeof(*lease));
	if(net_json_int(json,"version",0,0,INT_MAX)!=LEASE_VERSION||
	   strcmp(net_json_string(json,"link",""),c->link)){
		r=EINVAL;goto out;
	}
	if((r=read_v4(json,"address",&address))||
	   (r=read_v4(json,"server",&server))){
		r=EINVAL;goto out;
	}
	prefix=net_json_int(json,"prefix",0,0,32);
	if(!prefix||!dhcp_address_usable(address,(unsigned)prefix)){
		r=EINVAL;goto out;
	}
	infinite=cJSON_GetObjectItemCaseSensitive(json,"infinite");
	if(!cJSON_IsBool(infinite)){r=EINVAL;goto out;}
	acquired=net_json_i64(json,"acquired_wall_ms",-1,0,INT64_MAX);
	if(acquired<0||(uint64_t)acquired>wall){r=EINVAL;goto out;}
	lease->address_raw=address;lease->prefix=(unsigned)prefix;
	lease->server_raw=server;
	format_v4(address,lease->address,sizeof(lease->address));
	format_v4(server,lease->server,sizeof(lease->server));
	lease->infinite=cJSON_IsTrue(infinite);
	if(lease->infinite){
		if(cJSON_GetObjectItemCaseSensitive(json,"duration_ms")){
			r=EINVAL;goto out;
		}
	}else{
		duration=net_json_i64(json,"duration_ms",-1,1,
			DHCPD_LEASE_MAX_MS);
		renew=net_json_i64(json,"renew_after_ms",-1,1,
			DHCPD_LEASE_MAX_MS);
		rebind=net_json_i64(json,"rebind_after_ms",-1,1,
			DHCPD_LEASE_MAX_MS);
		if(duration<0||renew<=0||rebind<=renew||duration<=rebind){
			r=EINVAL;goto out;
		}
		elapsed=wall-(uint64_t)acquired;
		if(elapsed>=(uint64_t)duration){r=ESTALE;goto out;}
		remaining=(uint64_t)duration-elapsed;
		renew_left=(uint64_t)renew>elapsed?(uint64_t)renew-elapsed:0;
		rebind_left=(uint64_t)rebind>elapsed?(uint64_t)rebind-elapsed:0;
		if(now>UINT64_MAX-remaining||now>UINT64_MAX-renew_left||
		   now>UINT64_MAX-rebind_left){r=EOVERFLOW;goto out;}
		lease->acquired_ms=now;
		lease->renew_ms=now+renew_left;
		lease->rebind_ms=now+rebind_left;
		lease->expire_ms=now+remaining;
	}
	c->lease=*lease;
	c->selected_server=server;
	c->offered=0;
	c->requested=address;
	c->lease_valid=false;
	r=0;
out:
	free(lease);
	cJSON_Delete(json);
	return r;
}

int dhcp_lease_load(dhcp_client*c){
	char file[NETD_PATH_MAX],*buffer;
	uint64_t now=net_now_ms(),wall=0;
	size_t length;
	int r;
	if((r=path(file,sizeof(file),c)))return r;
	if((r=wall_ms(&wall)))return r;
	if(!(buffer=malloc(65536)))return ENOMEM;
	if(net_read_regular(file,buffer,65535,&length)<0)r=errno;
	else r=dhcp_lease_restore(c,buffer,length,wall,now);
	free(buffer);
	if(r==EINVAL||r==ESTALE)dhcp_lease_clear(c);
	return r;
}

int dhcp_lease_clear(const dhcp_client*c){
	char file[NETD_PATH_MAX];
	int r;
	if((r=path(file,sizeof(file),c)))return r;
	return unlink(file)<0&&errno!=ENOENT?errno:0;
}
