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

static const char*store_path=DHCPD_SERVER_STORE;

static uint64_t wall_ms(void)
{
	struct timespec time;
	if(clock_gettime(CLOCK_REALTIME,&time)<0)return 0;
	return (uint64_t)time.tv_sec*1000U+(uint64_t)time.tv_nsec/1000000U;
}

static uint64_t floor_hash(const void*data,size_t length)
{
	const uint8_t*bytes=data;
	uint64_t hash=1469598103934665603ULL;
	for(size_t i=0;i<length;i++){
		hash^=bytes[i];
		hash*=1099511628211ULL;
	}
	return hash;
}

static int prepare_directory(void)
{
	char path[NETD_PATH_MAX];
	struct stat info;
	size_t length=strlcpy(path,store_path,sizeof(path));
	char*slash=strrchr(path,'/');
	int fd;
	if(length>=sizeof(path))return ENAMETOOLONG;
	if(!slash)return 0;
	*slash=0;
	if(mkdir(path,0700)<0&&errno!=EEXIST)return errno;
	fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return errno;
	if(fstat(fd,&info)<0||!S_ISDIR(info.st_mode)||info.st_uid!=geteuid()){
		int saved=errno;
		close(fd);
		return saved?:EACCES;
	}
	if((info.st_mode&0777)!=0700&&fchmod(fd,0700)<0){
		int saved=errno;
		close(fd);
		return saved;
	}
	close(fd);
	return 0;
}

int dhcp_server_store_prepare(void)
{
	return prepare_directory();
}

int dhcp_server_store_set_path(const char*path)
{
	store_path=path&&*path?path:DHCPD_SERVER_STORE;
	return 0;
}

static cJSON*server_record(const dhcp_server*server,uint64_t wall)
{
	cJSON*record=cJSON_CreateObject(),*leases=cJSON_CreateArray();
	if(!record||!leases){
		cJSON_Delete(record);
		cJSON_Delete(leases);
		return NULL;
	}
	cJSON_AddStringToObject(record,"id",server->config.id);
	cJSON_AddItemToObject(record,"leases",leases);
	for(size_t i=0;i<server->nleases;i++){
		const dhcp_server_lease*l=&server->leases[i];
		cJSON*item;
		char text[INET_ADDRSTRLEN];
		uint32_t address;
		if(l->state!=DHCP_ADDRESS_BOUND&&l->state!=DHCP_ADDRESS_DECLINED)
			continue;
		if(l->state==DHCP_ADDRESS_BOUND&&l->expire_ms<=net_now_ms())
			continue;
		item=cJSON_CreateObject();
		if(!item)continue;
		address=htonl(l->address);
		if(!inet_ntop(AF_INET,&address,text,sizeof(text))){
			cJSON_Delete(item);
			continue;
		}
		cJSON_AddStringToObject(item,"address",text);
		cJSON_AddStringToObject(item,"state",l->state==DHCP_ADDRESS_BOUND?
			"bound":"declined");
		if(l->hardware_len){
			char*hex=net_hex_encode(l->hardware,l->hardware_len);
			if(hex){
				cJSON_AddStringToObject(item,"hardware_hex",hex);
				free(hex);
			}
		}
		if(l->client_id_len){
			char*hex=net_hex_encode(l->client_id,l->client_id_len);
			if(hex){
				cJSON_AddStringToObject(item,"client_id_hex",hex);
				free(hex);
			}
		}
		if(l->hostname[0])cJSON_AddStringToObject(item,"hostname",l->hostname);
		cJSON_AddNumberToObject(item,"acquired_wall_ms",(double)(wall-
			(uint64_t)MIN(net_now_ms()>l->acquired_ms?net_now_ms()-
			l->acquired_ms:0,wall)));
		cJSON_AddNumberToObject(item,"expire_wall_ms",
			(double)(wall+(l->expire_ms>net_now_ms()?
			l->expire_ms-net_now_ms():0)));
		cJSON_AddItemToArray(leases,item);
	}
	return record;
}

int dhcp_server_store_save(dhcpd*d)
{
	cJSON*root=NULL,*servers=NULL,*records=NULL;
	char*servers_text=NULL,*text=NULL;
	size_t servers_length=0,length=0;
	uint64_t wall=wall_ms();
	int r=0;
	if(!d)return EINVAL;
	if(!(records=cJSON_CreateArray()))return ENOMEM;
	for(size_t i=0;i<d->nservers;i++){
		cJSON*record;
		if(!d->servers[i].configured)continue;
		record=server_record(&d->servers[i],wall);
		if(!record){
			r=ENOMEM;
			goto done;
		}
		cJSON_AddItemToArray(records,record);
	}
	if(!(root=cJSON_CreateObject())||
	   !(servers=cJSON_Duplicate(records,1))){
		r=ENOMEM;
		goto done;
	}
	servers_text=net_json_print(servers,&servers_length);
	if(!servers_text){
		r=ENOMEM;
		goto done;
	}
	cJSON_AddNumberToObject(root,"version",1);
	cJSON_AddItemToObject(root,"servers",servers);
	servers=NULL;
	{
		char checksum[17];
		snprintf(checksum,sizeof(checksum),"%016llx",
			(unsigned long long)floor_hash(servers_text,servers_length));
		cJSON_AddStringToObject(root,"checksum",checksum);
	}
	text=net_json_print(root,&length);
	if(!text){
		r=ENOMEM;
		goto done;
	}
	if((r=prepare_directory()))goto done;
	if(length>256U*1024U){
		r=E2BIG;
		goto done;
	}
	if(net_write_atomic(store_path,text,length,0600)<0)r=errno;
done:
	free(servers_text);
	free(text);
	cJSON_Delete(servers);
	cJSON_Delete(records);
	cJSON_Delete(root);
	return r;
}

static bool hex_bytes(const cJSON*item,uint8_t*out,size_t capacity,
	size_t*length)
{
	const char*text=item&&cJSON_IsString(item)?item->valuestring:NULL;
	static const char hex[]="0123456789abcdef";
	size_t used=0;
	if(!text)return false;
	while(text[0]&&text[1]){
		const char*high=strchr(hex,text[0]),*low=strchr(hex,text[1]);
		if(!high||!low||used>=capacity)return false;
		out[used++]=(uint8_t)(((high-hex)<<4)|(low-hex));
		text+=2;
	}
	if(*text)return false;
	*length=used;
	return true;
}

static bool parse_address(const char*text,uint32_t*address)
{
	struct in_addr parsed;
	if(!text||inet_pton(AF_INET,text,&parsed)!=1)return false;
	*address=ntohl(parsed.s_addr);
	return net_ipv4_unicast(*address);
}

static uint64_t max_lease_ms(dhcpd*d)
{
	uint64_t maximum=86400000U;
	for(size_t i=0;i<d->nservers;i++)
		if(d->servers[i].configured&&
		   (uint64_t)d->servers[i].config.lease_seconds*1000U>maximum)
			maximum=(uint64_t)d->servers[i].config.lease_seconds*1000U;
	return maximum;
}

static int load_record(dhcpd*d,const cJSON*record,uint64_t wall,uint64_t now)
{
	const char*id=net_json_string(record,"id",NULL);
	const cJSON*leases=cJSON_GetObjectItemCaseSensitive(record,"leases");
	dhcp_server*server=NULL;
	if(!id||!cJSON_IsArray(leases))return EINVAL;
	for(size_t i=0;i<d->nservers;i++)
		if(d->servers[i].configured&&!strcmp(d->servers[i].config.id,id)){
			server=&d->servers[i];
			break;
		}
	if(!server)return 0;
	for(const cJSON*item=leases->child;item;item=item->next){
		const char*state=net_json_string(item,"state",NULL);
		const char*hostname=net_json_string(item,"hostname",NULL);
		uint32_t address;
		size_t hardware_len=0,client_len=0;
		uint8_t hardware[16],client[255];
		dhcp_server_lease*lease;
		dhcp_lease_state value;
		int64_t acquired,expire;
		if(!parse_address(net_json_string(item,"address",NULL),&address)||
		   !state)continue;
		lease=dhcp_server_lease_find(server,address);
		if(!lease)continue;
		if(!strcmp(state,"bound"))value=DHCP_ADDRESS_BOUND;
		else if(!strcmp(state,"declined"))value=DHCP_ADDRESS_DECLINED;
		else continue;
		if(!hex_bytes(cJSON_GetObjectItemCaseSensitive(item,
		   "hardware_hex"),hardware,sizeof(hardware),&hardware_len)&&
		   hardware_len)continue;
		if(!hex_bytes(cJSON_GetObjectItemCaseSensitive(item,
		   "client_id_hex"),client,sizeof(client),&client_len)&&
		   client_len)continue;
		if(hardware_len>sizeof(lease->hardware)||
		   client_len>sizeof(lease->client_id))continue;
		acquired=net_json_i64(item,"acquired_wall_ms",0,0,INT64_MAX);
		expire=net_json_i64(item,"expire_wall_ms",0,0,INT64_MAX);
		if(value==DHCP_ADDRESS_BOUND&&(!expire||expire<=(int64_t)wall))
			continue;
		if(value==DHCP_ADDRESS_DECLINED&&(!expire||expire<=(int64_t)wall))
			continue;
		lease->state=value;
		lease->hardware_len=hardware_len;
		memcpy(lease->hardware,hardware,hardware_len);
		lease->client_id_len=client_len;
		memcpy(lease->client_id,client,client_len);
		if(hostname)strlcpy(lease->hostname,hostname,sizeof(lease->hostname));
		lease->acquired_ms=now;
		if(!acquired||acquired>(int64_t)wall||
		   (uint64_t)expire<wall)
			lease->expire_ms=now+max_lease_ms(d);
		else lease->expire_ms=now+(uint64_t)(expire-(int64_t)wall);
		lease->durable=true;
	}
	return 0;
}

int dhcp_server_store_load(dhcpd*d)
{
	char*buffer=malloc(256U*1024U+1);
	size_t length=0;
	uint64_t wall,now;
	cJSON*root=NULL,*servers,*checksum;
	int r=0;
	if(!buffer||!d){
		free(buffer);
		return ENOMEM;
	}
	if(net_read_regular(store_path,buffer,256U*1024U,&length)<0){
		r=errno;
		if(r==ENOENT)r=0;
		goto done;
	}
	buffer[length]=0;
	if(!(root=net_json_load(buffer,length))){
		r=EINVAL;
		goto done;
	}
	servers=cJSON_GetObjectItemCaseSensitive(root,"servers");
	checksum=cJSON_GetObjectItemCaseSensitive(root,"checksum");
	if(net_json_int(root,"version",0,0,INT_MAX)!=1||
	   !cJSON_IsArray(servers)||!cJSON_IsString(checksum)){
		r=EINVAL;
		goto done;
	}
	{
		char*text=net_json_print(servers,&length);
		char expected[17];
		if(!text){
			r=ENOMEM;
			goto done;
		}
		snprintf(expected,sizeof(expected),"%016llx",
			(unsigned long long)floor_hash(text,length));
		free(text);
		if(strcmp(expected,checksum->valuestring)){
			r=EINVAL;
			goto done;
		}
	}
	wall=wall_ms();
	now=net_now_ms();
	for(const cJSON*record=servers->child;record;record=record->next){
		r=load_record(d,record,wall,now);
		if(r)goto done;
	}
done:
	cJSON_Delete(root);
	free(buffer);
	return r;
}
