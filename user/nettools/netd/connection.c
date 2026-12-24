/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<limits.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<syscall.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

#define NETD_SYS_PIDFD_OPEN 434
#define NETD_ROUTE_MIN_PREFIX 8U
#define NETD_MTU_STATE_DIR "/run/netd"
#define NETD_MTU_STATE NETD_MTU_STATE_DIR "/mtu.json"
#define NETD_MTU_STATE_MAX 32768U

static const char*mtu_state_file=NETD_MTU_STATE;

void netd_mtu_state_set_path(const char*path){
	mtu_state_file=path&&*path?path:NETD_MTU_STATE;
}

static bool json_has(const cJSON*array,const cJSON*value){
	if(!array||!cJSON_IsArray(array)||!value)return false;
	for(const cJSON*item=array->child;item;item=item->next){
		char*left=net_json_print(item,NULL),*right=net_json_print(value,NULL);
		bool same=left&&right&&!strcmp(left,right);
		free(left);free(right);
		if(same)return true;
	}
	return false;
}

/*
 * Whether the network a connection already applies satisfies everything
 * another profile asks for. A profile that asks only for a subset, for
 * example an address another profile added, shares that connection instead
 * of replacing it.
 */
bool netd_network_covers(const cJSON*existing,const cJSON*requested){
	static const char*const scalar_keys[]={"up","mtu","mac"};
	const cJSON*addresses,*routes,*dhcp,*dns,*dns_servers,*dns_search;
	if(!existing||!requested)return false;
	for(size_t i=0;i<ARRAY_SIZE(scalar_keys);i++){
		const cJSON*value=cJSON_GetObjectItemCaseSensitive(requested,
			scalar_keys[i]);
		if(!value)continue;
		if(!cJSON_Compare(value,cJSON_GetObjectItemCaseSensitive(existing,
			scalar_keys[i]),true))return false;
	}
	if((addresses=cJSON_GetObjectItemCaseSensitive(requested,"addresses")))
		for(const cJSON*item=addresses->child;item;item=item->next)
			if(!json_has(cJSON_GetObjectItemCaseSensitive(existing,
				"addresses"),item))return false;
	if((routes=cJSON_GetObjectItemCaseSensitive(requested,"routes")))
		for(const cJSON*item=routes->child;item;item=item->next)
			if(!json_has(cJSON_GetObjectItemCaseSensitive(existing,
				"routes"),item))return false;
	if((dhcp=cJSON_GetObjectItemCaseSensitive(requested,"dhcp"))&&
	   cJSON_IsTrue(dhcp)&&
	   !net_json_bool(existing,"dhcp",false))return false;
	dns=cJSON_GetObjectItemCaseSensitive(requested,"dns");
	if(dns){
		dns_servers=cJSON_GetObjectItemCaseSensitive(dns,"servers");
		dns_search=cJSON_GetObjectItemCaseSensitive(dns,"search");
		for(const cJSON*item=dns_servers?dns_servers->child:NULL;item;
			item=item->next)
			if(!json_has(cJSON_GetObjectItemCaseSensitive(
				cJSON_GetObjectItemCaseSensitive(existing,"dns"),
				"servers"),item))return false;
		for(const cJSON*item=dns_search?dns_search->child:NULL;item;
			item=item->next)
			if(!json_has(cJSON_GetObjectItemCaseSensitive(
				cJSON_GetObjectItemCaseSensitive(existing,"dns"),
				"search"),item))return false;
	}
	return true;
}

typedef struct netd_route_key{
	struct in_addr v4;
	struct in6_addr v6;
	bool ipv6;
	bool keyword;
	unsigned prefix;
}netd_route_key;

static bool route_key(const char*destination,netd_route_key*key){
	const char*slash;
	char address[INET6_ADDRSTRLEN];
	char*end;
	size_t length;
	unsigned long prefix;
	memset(key,0,sizeof(*key));
	if(!destination)return false;
	if(!strcmp(destination,"default")){
		key->keyword=true;
		return true;
	}
	slash=strchr(destination,'/');
	if(!slash||!slash[1])return false;
	prefix=strtoul(slash+1,&end,10);
	if(*end||prefix>128)return false;
	length=(size_t)(slash-destination);
	if(!length||length>=sizeof(address))return false;
	memcpy(address,destination,length);
	address[length]=0;
	key->ipv6=strchr(address,':')!=NULL;
	if(key->ipv6){
		if(prefix>128||inet_pton(AF_INET6,address,&key->v6)!=1)
			return false;
	}else{
		if(prefix>32||inet_pton(AF_INET,address,&key->v4)!=1)
			return false;
	}
	key->prefix=(unsigned)prefix;
	return true;
}

bool netd_route_is_default(const char*destination){
	static const struct in6_addr zero6={0};
	netd_route_key key;
	if(!route_key(destination,&key))return false;
	if(key.keyword)return true;
	if(key.prefix==0)
		return key.ipv6?!memcmp(&key.v6,&zero6,sizeof(zero6)):
			!key.v4.s_addr;
	if(key.prefix!=1)return false;
	if(key.ipv6)
		return (key.v6.s6_addr[0]==0x00||key.v6.s6_addr[0]==0x80)&&
			!memcmp(key.v6.s6_addr+1,&zero6,sizeof(zero6)-1);
	return key.v4.s_addr==0||key.v4.s_addr==htonl(0x80000000U);
}

/*
 * A lease route with a prefix shorter than a /8 covers more than a
 * class A network, so it can stand in for a default route just like the
 * /1 halves of the address space can.
 */
bool netd_route_covers_default(const char*destination){
	netd_route_key key;
	if(netd_route_is_default(destination))return true;
	if(!route_key(destination,&key))return false;
	return key.prefix<NETD_ROUTE_MIN_PREFIX;
}

static cJSON*dhcp_client_config(const cJSON*network){
	return cJSON_GetObjectItemCaseSensitive(network,"dhcp_client");
}

bool netd_dhcp_use_routes(const cJSON*network){
	return net_json_bool(dhcp_client_config(network),"use_routes",true);
}

bool netd_dhcp_use_mtu(const cJSON*network){
	return net_json_bool(dhcp_client_config(network),"use_mtu",true);
}

static int kernel_generation(netd*n,uint64_t*out){
	ipcbus_result result={0};
	int64_t value;
	int r;
	if(ipcbus_read_property(n->bus,NETD_KERNEL_BUS,"Generation",&result)<0)
		return errno;
	r=result.status<0?-result.status:
		ipcbus_view_int(result.value,&value)&&value>0?0:EINVAL;
	if(!r)*out=(uint64_t)value;
	ipcbus_result_release(n->bus,&result);
	return r;
}

static void kernel_object(ipcbus_writer*w,netd_link*link){
	ipcbus_write_key(w,"kernel");
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ifindex");
	ipcbus_write_int(w,link->kernel.ifindex);
	ipcbus_write_key(w,"incarnation");
	ipcbus_write_int(w,link->kernel.incarnation);
	ipcbus_write_map_end(w);
}

static int call_link(netd*n,netd_link*link,const char*name,
	ipcbus_writer*w,ipcbus_value**result){
	char path[NETD_PATH_MAX];
	snprintf(path,sizeof(path),NETD_KERNEL_BUS"/Links/%s",link->id);
	return net_bus_call_writer(n->bus,path,name,w,result);
}

static int set_link(netd*n,netd_link*link,cJSON*network){
	ipcbus_writer w;
	uint8_t mac[6];
	const char*mac_text=net_json_string(network,"mac",NULL);
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	kernel_object(&w,link);
	ipcbus_write_key(&w,"up");
	ipcbus_write_bool(&w,net_json_bool(network,"up",true));
	if(cJSON_GetObjectItemCaseSensitive(network,"mtu")){
		ipcbus_write_key(&w,"mtu");
		ipcbus_write_int(&w,net_json_int(network,"mtu",link->mtu,68,65535));
	}
	if(mac_text&&!net_parse_hardware(mac_text,mac,sizeof(mac))){
		ipcbus_write_key(&w,"mac");
		ipcbus_write_blob(&w,mac,6);
	}
	ipcbus_write_map_end(&w);
	r=call_link(n,link,"SetLink",&w,NULL);
	ipcbus_writer_fini(&w);
	return r;
}

static int set_ipv6(netd*n,netd_link*link,cJSON*network,unsigned metric,
	unsigned priority,bool ra_default){
	cJSON*ipv6=cJSON_GetObjectItemCaseSensitive(network,"ipv6");
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	kernel_object(&w,link);
	ipcbus_write_key(&w,"accept_ra");
	ipcbus_write_bool(&w,ipv6?net_json_bool(ipv6,"accept_ra",true):true);
	ipcbus_write_key(&w,"autoconf");
	ipcbus_write_bool(&w,ipv6?net_json_bool(ipv6,"autoconf",true):true);
	ipcbus_write_key(&w,"accept_ra_default");
	ipcbus_write_bool(&w,ra_default);
	ipcbus_write_key(&w,"default_metric");
	ipcbus_write_int(&w,metric);
	ipcbus_write_key(&w,"default_priority");
	ipcbus_write_int(&w,priority);
	ipcbus_write_map_end(&w);
	r=call_link(n,link,"SetIpv6",&w,NULL);
	ipcbus_writer_fini(&w);
	return r;
}

static int split_cidr(const char*text,char*address,size_t size,unsigned*prefix,
	int*family){
	const char*slash=strchr(text,'/');
	char*end;
	unsigned long value;
	if(!slash||(size_t)(slash-text)>=size)return EINVAL;
	memcpy(address,text,(size_t)(slash-text));
	address[slash-text]=0;
	value=strtoul(slash+1,&end,10);
	if(*end)return EINVAL;
	*family=strchr(address,':')?6:4;
	if(value>(*family==4?32U:128U))return EINVAL;
	*prefix=(unsigned)value;
	return 0;
}

static int write_address(ipcbus_writer*w,const char*text,uint64_t valid){
	char address[64];
	unsigned prefix;
	int family;
	if(split_cidr(text,address,sizeof(address),&prefix,&family))return EINVAL;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"family");ipcbus_write_int(w,family);
	ipcbus_write_key(w,"address");ipcbus_write_string(w,address);
	ipcbus_write_key(w,"prefix");ipcbus_write_int(w,prefix);
	if(valid){ipcbus_write_key(w,"valid_until_ms");ipcbus_write_int(w,valid);}
	ipcbus_write_map_end(w);
	return 0;
}

static int write_route(ipcbus_writer*w,const char*destination,
	const char*gateway,int metric,unsigned priority,uint64_t valid){
	char text[64];
	netd_route_key key;
	int family;
	if(!strcmp(destination,"default")){
		if(!gateway)return EINVAL;
		family=strchr(gateway,':')?6:4;
		strlcpy(text,family==6?"::/0":"0.0.0.0/0",sizeof(text));
	}else{
		family=strchr(destination,':')?6:4;
		strlcpy(text,destination,sizeof(text));
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"family");ipcbus_write_int(w,family);
	ipcbus_write_key(w,"destination");ipcbus_write_string(w,text);
	if(gateway){ipcbus_write_key(w,"gateway");ipcbus_write_string(w,gateway);}
	ipcbus_write_key(w,"metric");ipcbus_write_int(w,metric);
	if(priority&&route_key(text,&key)&&!key.prefix){
		ipcbus_write_key(w,"priority");ipcbus_write_int(w,priority);
	}
	if(valid){ipcbus_write_key(w,"valid_until_ms");ipcbus_write_int(w,valid);}
	ipcbus_write_map_end(w);
	return 0;
}

int netd_write_routes(ipcbus_writer*w,const cJSON*routes,bool never_default,
	int metric,unsigned priority,uint64_t valid){
	int r=0;
	for(const cJSON*item=routes?routes->child:NULL;item&&!r;item=item->next)
		if(cJSON_IsObject(item)){
			const char*destination=net_json_string(item,"destination","default");
			if(never_default&&netd_route_covers_default(destination))continue;
			r=write_route(w,destination,net_json_string(item,"gateway",NULL),
				net_json_int(item,"metric",metric,0,32766),priority,valid);
		}
	return r;
}

static uint64_t lease_valid(netd_connection*c){
	if(c->lease&&net_json_bool(c->lease,"infinite",false))return 0;
	return c->lease_expire_ms;
}

uint64_t netd_json_hash(const cJSON*value){
	char*text=net_json_print(value,NULL);
	uint64_t hash=1469598103934665603ULL;
	if(!text)return 0;
	for(const unsigned char*at=(const unsigned char*)text;*at;at++){
		hash^=*at;
		hash*=1099511628211ULL;
	}
	free(text);
	return hash;
}

static int set_lease_mtu(netd*n,netd_link*link,int mtu){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	kernel_object(&w,link);
	ipcbus_write_key(&w,"mtu");
	ipcbus_write_int(&w,mtu);
	ipcbus_write_map_end(&w);
	r=call_link(n,link,"SetLink",&w,NULL);
	ipcbus_writer_fini(&w);
	return r;
}

unsigned netd_mtu_restore(const cJSON*network,unsigned saved){
	return (unsigned)net_json_int(network,"mtu",(int)saved,68,65535);
}

/*
 * The MTU a lease asks for, and what to put back when a later lease
 * drops the option.  A lease without the option only restores an MTU
 * this connection changed; an admin value is never replaced.
 */
unsigned netd_lease_mtu_target(const cJSON*network,const cJSON*lease,
	int lease_mtu,unsigned saved_mtu,unsigned link_mtu,
	int*next_lease_mtu,unsigned*next_saved_mtu){
	int mtu;
	unsigned restore;
	if(next_lease_mtu)*next_lease_mtu=lease_mtu;
	if(next_saved_mtu)*next_saved_mtu=saved_mtu;
	if(!lease)return 0;
	mtu=net_json_int(lease,"mtu",0,68,65535);
	if(mtu){
		if(next_lease_mtu)*next_lease_mtu=mtu;
		if(!lease_mtu&&next_saved_mtu)*next_saved_mtu=link_mtu;
		return (unsigned)mtu;
	}
	if(!lease_mtu&&!saved_mtu)return 0;
	restore=netd_mtu_restore(network,saved_mtu);
	if(next_lease_mtu)*next_lease_mtu=0;
	if(next_saved_mtu)*next_saved_mtu=0;
	return restore;
}

int netd_apply_lease_mtu(netd*n,netd_connection*connection,
	netd_link*link,const cJSON*network){
	int next_lease;
	unsigned next_saved,mtu;
	int r;
	if(!connection->lease||!netd_dhcp_use_mtu(network))return 0;
	next_lease=connection->lease_mtu;
	next_saved=connection->saved_mtu;
	mtu=netd_lease_mtu_target(network,connection->lease,
		connection->lease_mtu,connection->saved_mtu,link->mtu,
		&next_lease,&next_saved);
	if(mtu&&mtu!=link->mtu&&(r=set_lease_mtu(n,link,(int)mtu)))return r;
	if(next_lease!=connection->lease_mtu||
	   next_saved!=connection->saved_mtu){
		connection->lease_mtu=next_lease;
		connection->saved_mtu=next_saved;
		if((r=netd_mtu_state_save(link->id,next_lease,next_saved)))
			fprintf(stderr,"netd: %s: cannot save lease MTU state: %s\n",
				link->id,strerror(r));
	}
	return 0;
}

static int mtu_state_directory(void){
	if(mkdir("/run",0755)<0&&errno!=EEXIST)return errno;
	if(mkdir(NETD_MTU_STATE_DIR,0700)<0&&errno!=EEXIST)return errno;
	return 0;
}

static cJSON*mtu_state_read(int*status){
	char*buffer;
	size_t length=0;
	cJSON*root;
	if(!(buffer=malloc(NETD_MTU_STATE_MAX))){
		*status=ENOMEM;
		return NULL;
	}
	if(net_read_regular(mtu_state_file,buffer,NETD_MTU_STATE_MAX,&length)<0){
		*status=errno==ENOENT?0:errno;
		free(buffer);
		return NULL;
	}
	root=net_json_load(buffer,length);
	free(buffer);
	if(!cJSON_IsObject(root)){
		cJSON_Delete(root);
		*status=EINVAL;
		return NULL;
	}
	*status=0;
	return root;
}

static int mtu_state_write(cJSON*root){
	char*text=net_json_print(root,NULL);
	size_t length;
	int r;
	if(!text)return ENOMEM;
	length=strlen(text);
	if((r=mtu_state_directory())){free(text);return r;}
	if(net_write_atomic(mtu_state_file,text,length,0600)<0)r=errno;
	free(text);
	return r;
}

int netd_mtu_state_load(const char*link,int*lease_mtu,unsigned*saved_mtu){
	const cJSON*entry;
	cJSON*root;
	int lease,saved,status;
	if(!link||!*link||!lease_mtu||!saved_mtu)return EINVAL;
	*lease_mtu=0;*saved_mtu=0;
	root=mtu_state_read(&status);
	if(!root)return status;
	entry=cJSON_GetObjectItemCaseSensitive(root,link);
	if(!entry){cJSON_Delete(root);return 0;}
	lease=net_json_int(entry,"lease_mtu",-1,0,65535);
	saved=net_json_int(entry,"saved_mtu",-1,0,65535);
	if(lease<0||saved<0){cJSON_Delete(root);return EINVAL;}
	*lease_mtu=lease;*saved_mtu=(unsigned)saved;
	cJSON_Delete(root);
	return 0;
}

int netd_mtu_state_save(const char*link,int lease_mtu,unsigned saved_mtu){
	cJSON*root,*entry;
	int r,status;
	if(!link||!*link||lease_mtu<0||lease_mtu>65535||saved_mtu>65535)
		return EINVAL;
	if(!lease_mtu&&!saved_mtu)return netd_mtu_state_clear(link);
	root=mtu_state_read(&status);
	if(!root&&!(root=cJSON_CreateObject()))return ENOMEM;
	entry=cJSON_CreateObject();
	if(!entry){cJSON_Delete(root);return ENOMEM;}
	cJSON_AddNumberToObject(entry,"lease_mtu",lease_mtu);
	cJSON_AddNumberToObject(entry,"saved_mtu",saved_mtu);
	if(cJSON_GetObjectItemCaseSensitive(root,link)){
		if(!cJSON_ReplaceItemInObjectCaseSensitive(root,link,entry)){
			cJSON_Delete(entry);cJSON_Delete(root);return ENOMEM;
		}
	}else if(!cJSON_AddItemToObject(root,link,entry)){
		cJSON_Delete(entry);cJSON_Delete(root);return ENOMEM;
	}
	r=mtu_state_write(root);
	cJSON_Delete(root);
	return r;
}

int netd_mtu_state_clear(const char*link){
	cJSON*root;
	int r,status;
	if(!link||!*link)return EINVAL;
	root=mtu_state_read(&status);
	if(!root)return 0;
	if(!cJSON_GetObjectItemCaseSensitive(root,link)){
		cJSON_Delete(root);
		return 0;
	}
	cJSON_DeleteItemFromObjectCaseSensitive(root,link);
	if(!root->child){
		cJSON_Delete(root);
		if(unlink(mtu_state_file)<0&&errno!=ENOENT)return errno;
		return 0;
	}
	r=mtu_state_write(root);
	cJSON_Delete(root);
	return r;
}

static int apply_once(netd*n,netd_connection*connection,netd_link*link,
	cJSON*profile_value,uint64_t generation){
	cJSON*network=cJSON_GetObjectItemCaseSensitive(profile_value,"network");
	cJSON*addresses=cJSON_GetObjectItemCaseSensitive(network,"addresses");
	cJSON*routes=cJSON_GetObjectItemCaseSensitive(network,"routes");
	cJSON*lease=connection->lease;
	cJSON*lease_routes=lease?cJSON_GetObjectItemCaseSensitive(lease,"routes"):NULL;
	ipcbus_writer w;
	unsigned metric=connection->route_metric,priority=connection->route_priority;
	int r=0;
	bool use_routes=netd_dhcp_use_routes(network);
	bool never_default=net_json_bool(network,"never_default",false);
	uint64_t valid=lease_valid(connection);
	if((r=netd_apply_lease_mtu(n,connection,link,network)))return r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	kernel_object(&w,link);
	ipcbus_write_key(&w,"owner");ipcbus_write_string(&w,n->owner_id);
	ipcbus_write_key(&w,"expected_generation");
	ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"addresses");ipcbus_write_array_begin(&w);
	if(lease){
		const char*address=net_json_string(lease,"address","");
		char cidr[80];
		int prefix=net_json_int(lease,"prefix",32,0,128);
		snprintf(cidr,sizeof(cidr),"%s/%d",address,prefix);
		if(write_address(&w,cidr,valid))r=EINVAL;
	}
	for(cJSON*item=addresses?addresses->child:NULL;item&&!r;
	    item=item->next)
		if(cJSON_IsString(item)&&write_address(&w,item->valuestring,0))r=EINVAL;
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"routes");ipcbus_write_array_begin(&w);
	r=netd_write_routes(&w,routes,never_default,metric,priority,0);
	if(use_routes&&lease&&!never_default){
		cJSON*routers=cJSON_GetObjectItemCaseSensitive(lease,"routers");
		if(cJSON_IsArray(routers)&&routers->child)
			r=write_route(&w,"default",routers->child->valuestring,metric,
				priority,valid);
	}
	if(!r&&use_routes)
		r=netd_write_routes(&w,lease_routes,never_default,metric,priority,valid);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!r)r=call_link(n,link,"Apply",&w,NULL);
	ipcbus_writer_fini(&w);
	return r;
}

static int apply_connection(netd*n,netd_connection*connection,netd_link*link,
	cJSON*profile){
	uint64_t generation;
	int r,i;
	for(i=0;i<2;i++){
		if((r=kernel_generation(n,&generation)))return r;
		r=apply_once(n,connection,link,profile,generation);
		if(r!=ESTALE)return r;
	}
	return r;
}

static int write_address_spec(ipcbus_writer*w,const cJSON*item){
	const char*address=net_json_string(item,"address",NULL);
	int family=net_json_int(item,"family",0,4,6);
	int prefix=net_json_int(item,"prefix",-1,0,family==4?32:128);
	int64_t preferred=net_json_i64(item,"preferred_until_ms",0,0,INT64_MAX);
	int64_t valid=net_json_i64(item,"valid_until_ms",0,0,INT64_MAX);
	if(!cJSON_IsObject(item)||!address||!family||prefix<0)return EINVAL;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"family");ipcbus_write_int(w,family);
	ipcbus_write_key(w,"address");ipcbus_write_string(w,address);
	ipcbus_write_key(w,"prefix");ipcbus_write_int(w,prefix);
	if(preferred){ipcbus_write_key(w,"preferred_until_ms");
		ipcbus_write_int(w,preferred);}
	if(valid){ipcbus_write_key(w,"valid_until_ms");ipcbus_write_int(w,valid);}
	ipcbus_write_map_end(w);
	return 0;
}

static int write_route_spec(ipcbus_writer*w,const cJSON*item){
	const char*destination=net_json_string(item,"destination",NULL);
	const char*gateway=net_json_string(item,"gateway",NULL);
	const char*source=net_json_string(item,"source",NULL);
	int family=net_json_int(item,"family",0,4,6);
	int metric=net_json_int(item,"metric",-1,0,32766);
	int64_t valid=net_json_i64(item,"valid_until_ms",0,0,INT64_MAX);
	if(!cJSON_IsObject(item)||!destination||!family||metric<0)return EINVAL;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"family");ipcbus_write_int(w,family);
	ipcbus_write_key(w,"destination");ipcbus_write_string(w,destination);
	if(gateway){ipcbus_write_key(w,"gateway");ipcbus_write_string(w,gateway);}
	if(source){ipcbus_write_key(w,"source");ipcbus_write_string(w,source);}
	ipcbus_write_key(w,"metric");ipcbus_write_int(w,metric);
	if(valid){ipcbus_write_key(w,"valid_until_ms");ipcbus_write_int(w,valid);}
	ipcbus_write_map_end(w);
	return 0;
}

static int apply_specs_once(netd*n,netd_connection*connection,netd_link*link,
	cJSON*network,uint64_t generation){
	cJSON*addresses=cJSON_GetObjectItemCaseSensitive(network,"addresses");
	cJSON*routes=cJSON_GetObjectItemCaseSensitive(network,"routes");
	ipcbus_writer w;
	int r=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	kernel_object(&w,link);
	ipcbus_write_key(&w,"owner");ipcbus_write_string(&w,n->owner_id);
	ipcbus_write_key(&w,"expected_generation");
	ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"addresses");ipcbus_write_array_begin(&w);
	for(cJSON*item=addresses?addresses->child:NULL;item&&!r;item=item->next)
		r=write_address_spec(&w,item);
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"routes");ipcbus_write_array_begin(&w);
	for(cJSON*item=routes?routes->child:NULL;item&&!r;item=item->next)
		r=write_route_spec(&w,item);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(!r)r=call_link(n,link,"Apply",&w,NULL);
	ipcbus_writer_fini(&w);
	(void)connection;
	return r;
}

static int apply_specs(netd*n,netd_connection*connection,netd_link*link,
	cJSON*network){
	uint64_t generation;
	int r,i;
	for(i=0;i<2;i++){
		if((r=kernel_generation(n,&generation)))return r;
		r=apply_specs_once(n,connection,link,network,generation);
		if(r!=ESTALE)return r;
	}
	return r;
}

int netd_manual_connection(netd*n,netd_link*link,cJSON*network,
	char*operation,size_t size){
	netd_connection*old=netd_connection_by_link(n,link->id),*c;
	char operation_id[NETD_PATH_MAX];
	int r;
	if(old)(void)netd_stop_connection(n,old,true,NULL,0);
	if(n->nconnections>=ARRAY_SIZE(n->connections))return ENOSPC;
	c=&n->connections[n->nconnections++];
	memset(c,0,sizeof(*c));
	c->state_prop=c->events=c->operation_prop=-1;
	snprintf(c->id,sizeof(c->id),"c%08x",++n->next_connection);
	strlcpy(c->link,link->id,sizeof(c->link));
	strlcpy(c->state,"configuring",sizeof(c->state));
	strlcpy(c->stage,"link",sizeof(c->stage));
	c->started_ms=net_now_ms();
	if(netd_connection_create_objects(n,c))return errno;
	link->managed=true;
	link->inhibited=true;
	strlcpy(link->connection,c->id,sizeof(link->connection));
	if((r=netd_operation(n,c->id,"running",operation_id,sizeof(operation_id))))
		return r;
	strlcpy(c->operation,operation_id,sizeof(c->operation));
	if(operation)snprintf(operation,size,"%s",operation_id);
	if((r=set_link(n,link,network)))goto failed;
	c->link_configured=true;
	if((r=set_ipv6(n,link,network,net_json_int(network,"metric",1280,0,32766),
		0,!net_json_bool(network,"never_default",false))))goto failed;
	c->ipv6_configured=true;
	if((r=apply_specs(n,c,link,network)))goto failed;
	c->kernel_applied=true;
	strlcpy(c->state,"connected",sizeof(c->state));
	strlcpy(c->stage,"done",sizeof(c->stage));
	(void)netd_operation_finish(n,c,"done",NULL);
	netd_generation(n);
	(void)netd_snapshot(n);
	netd_publish_connections(n);
	netd_event(n,"state-changed",link->id,operation_id,NULL);
	return 0;
failed:
	strlcpy(c->state,"failed",sizeof(c->state));
	strlcpy(c->last_error,strerror(r),sizeof(c->last_error));
	(void)netd_operation_finish(n,c,"failed",c->last_error);
	return r;
}

#define CONNECTION_METHOD(_name) \
static int connection_method_##_name(int bus,ipcbus_call*call, \
	const ipcbus_message*msg,void*data){ \
	netd_connection*connection=data; \
	(void)bus; \
	return netd_connection_method(connection->netd,connection,#_name,call,msg); \
}

CONNECTION_METHOD(Disconnect)
CONNECTION_METHOD(Renew)
CONNECTION_METHOD(Reconfigure)

int netd_connection_create_objects(netd*n,netd_connection*connection){
	char path[NETD_PATH_MAX];
	int r;
	connection->netd=n;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Connections/%s",connection->id);
	connection->state_prop=ipcbus_create_property(n->bus,path,"State",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(connection->state_prop<0)return errno;
	if((r=ipcbus_chmod(connection->state_prop,0444)))return errno;
	connection->events=ipcbus_create_channel(n->bus,path,"Events");
	if(connection->events<0)return errno;
	if((r=ipcbus_chmod(connection->events,0444)))return errno;
	r=ipcbus_create_method(n->bus,path,"Disconnect",
		connection_method_Disconnect,connection);
	if(r<0||ipcbus_chmod(r,0500)<0)return errno;
	r=ipcbus_create_method(n->bus,path,"Renew",connection_method_Renew,
		connection);
	if(r<0||ipcbus_chmod(r,0500)<0)return errno;
	r=ipcbus_create_method(n->bus,path,"Reconfigure",
		connection_method_Reconfigure,connection);
	if(r<0||ipcbus_chmod(r,0500)<0)return errno;
	return 0;
}

bool netd_owner_find(netd*n,uint64_t bus,pid_t tgid,unsigned*owner){
	for(unsigned i=0;i<ARRAY_SIZE(n->owners);i++){
		netd_owner*o=&n->owners[i];
		if(!o->used||o->bus!=bus||o->tgid!=tgid)continue;
		if(owner)*owner=i;
		return true;
	}
	return false;
}

int netd_owner_get(netd*n,uint64_t bus,pid_t tgid,unsigned*owner){
	int fd;
	if(!bus||tgid<=0)return EINVAL;
	if(netd_owner_find(n,bus,tgid,owner))return 0;
	for(unsigned i=0;i<ARRAY_SIZE(n->owners);i++){
		netd_owner*o=&n->owners[i];
		intn_t r;
		if(o->used)continue;
		r=syscall(NETD_SYS_PIDFD_OPEN,(uintn_t)tgid,0);
		if(r<0)return (int)-r;
		fd=(int)r;
		*o=(netd_owner){.used=true,.bus=bus,.tgid=tgid,.pidfd=fd};
		if(owner)*owner=i;
		return 0;
	}
	return ENOSPC;
}

int netd_connection_ref_add(netd*n,netd_connection*c,unsigned owner){
	netd_connection_ref*free_ref=NULL;
	if(owner>=ARRAY_SIZE(n->owners)||!n->owners[owner].used)return EINVAL;
	for(size_t i=0;i<ARRAY_SIZE(c->refs);i++){
		netd_connection_ref*r=&c->refs[i];
		if(!r->used){if(!free_ref)free_ref=r;continue;}
		if(r->owner!=owner)continue;
		if(r->count==UINT_MAX)return EOVERFLOW;
		r->count++;c->references++;
		return 0;
	}
	if(!free_ref)return ENOSPC;
	*free_ref=(netd_connection_ref){.used=true,.owner=owner,.count=1};
	c->references++;
	return 0;
}

unsigned netd_connection_ref_release(netd*n,netd_connection*c,unsigned owner){
	(void)n;
	for(size_t i=0;i<ARRAY_SIZE(c->refs);i++){
		netd_connection_ref*r=&c->refs[i];
		if(!r->used||r->owner!=owner)continue;
		if(!--r->count)memset(r,0,sizeof(*r));
		if(c->references)c->references--;
		break;
	}
	return c->references;
}

unsigned netd_connection_ref_release_owner(netd*n,netd_connection*c,
	unsigned owner){
	(void)n;
	for(size_t i=0;i<ARRAY_SIZE(c->refs);i++){
		netd_connection_ref*r=&c->refs[i];
		if(!r->used||r->owner!=owner)continue;
		c->references-=MIN(c->references,r->count);
		memset(r,0,sizeof(*r));
	}
	return c->references;
}

void netd_connection_ref_clear(netd*n,netd_connection*c){
	(void)n;
	memset(c->refs,0,sizeof(c->refs));
	c->references=0;
}

void netd_owner_gone(netd*n,unsigned owner){
	char error[256]="";
	if(owner>=ARRAY_SIZE(n->owners)||!n->owners[owner].used)return;
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		if(netd_connection_ref_release_owner(n,c,owner)||c->autoconnect)
			continue;
		if(strcmp(c->state,"disconnected"))
			(void)netd_stop_connection(n,c,true,NULL,0);
	}
	for(;;){
		netd_profile*found=NULL;
		for(size_t i=0;i<n->nprofiles;i++)
			if(n->profiles[i].ephemeral&&n->profiles[i].owner==owner){
				found=&n->profiles[i];break;
			}
		if(!found)break;
		char id[NETD_ID_MAX];
		strlcpy(id,found->id,sizeof(id));
		if(netd_profile_delete(n,found->id,n->config_revision,true,false,
			error,sizeof(error)))break;
		/* A Join keeps its credential in memory only, in a few slots. */
		(void)netd_secret_remove(n,id);
	}
	{
		bool used=false;
		for(size_t i=0;i<n->nconnections&&!used;i++)
			for(size_t j=0;j<ARRAY_SIZE(n->connections[i].refs);j++)
				if(n->connections[i].refs[j].used&&
				   n->connections[i].refs[j].owner==owner){used=true;break;}
		for(size_t i=0;i<n->nprofiles&&!used;i++)
			if(n->profiles[i].ephemeral&&n->profiles[i].owner==owner)
				used=true;
		if(used)return;
	}
	if(n->owners[owner].pidfd>=0)close(n->owners[owner].pidfd);
	memset(&n->owners[owner],0,sizeof(n->owners[owner]));
	n->owners[owner].pidfd=-1;
}

void netd_owner_reap(netd*n){
	for(unsigned i=0;i<ARRAY_SIZE(n->owners);i++){
		netd_owner*o=&n->owners[i];
		struct pollfd fd;
		if(!o->used)continue;
		fd=(struct pollfd){.fd=o->pidfd,.events=POLLIN};
		if(poll(&fd,1,0)>0&&(fd.revents&(POLLIN|POLLHUP)))
			netd_owner_gone(n,i);
	}
}


int netd_operation_action_result(netd*n,const char*action,const char*target,
	const char*state,const cJSON*result_value,char*path,size_t size){
	char id[NETD_ID_MAX];
	cJSON*value=cJSON_CreateObject();
	int prop;
	snprintf(id,sizeof(id),"o%08x",++n->next_operation);
	snprintf(path,size,NETD_BUS_PATH"/Operations/%s",id);
	if(!value)return ENOMEM;
	cJSON_AddStringToObject(value,"id",id);
	cJSON_AddStringToObject(value,"epoch",n->epoch);
	cJSON_AddStringToObject(value,"action",action?: "");
	cJSON_AddStringToObject(value,"target",target?: "");
	cJSON_AddStringToObject(value,"state",state);
	cJSON_AddNumberToObject(value,"generation",(double)n->generation);
	cJSON_AddNumberToObject(value,"started_ms",(double)net_now_ms());
	if(!strcmp(state,"done")||!strcmp(state,"failed")||
	   !strcmp(state,"cancelled"))
		cJSON_AddNumberToObject(value,"finished_ms",(double)net_now_ms());
	{
		cJSON*result=cJSON_CreateObject();
		if(!strcmp(action?: "","connection"))
			cJSON_AddStringToObject(result,"connection",target?: "");
		if(result_value)
			for(const cJSON*item=result_value->child;item;item=item->next)
				cJSON_AddItemToObject(result,item->string,
					cJSON_Duplicate(item,1));
		cJSON_AddItemToObject(value,"result",result);
	}
	cJSON_AddItemToObject(value,"last_error",cJSON_CreateObject());
	prop=net_bus_property(n->bus,path,"State",value);
	cJSON_Delete(value);
	if(prop<0)return errno;
	{
		netd_connection*c=!strcmp(action?: "","connection")?
			netd_connection_find(n,target):NULL;
		if(c){
			if(c->renew_pending)(void)netd_operation_finish(n,c,"cancelled",NULL);
			c->operation_prop=!strcmp(state,"running")?prop:-1;
		}
	}
	if(n->operations){
		cJSON*summary=cJSON_CreateObject();
		if(summary){
			cJSON_AddStringToObject(summary,"id",id);
			cJSON_AddStringToObject(summary,"state",state);
			cJSON_AddStringToObject(summary,"action",action?: "");
			cJSON_AddStringToObject(summary,"target",target?: "");
			cJSON_AddItemToArray(n->operations,summary);
			while(cJSON_GetArraySize(n->operations)>128)
				cJSON_DeleteItemFromArray(n->operations,0);
			if(n->operations_items>=0){
				cJSON*items=cJSON_CreateObject();
				if(items){
					cJSON_AddItemToObject(items,"Items",
						cJSON_Duplicate(n->operations,1));
					ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);
					net_json_write(&w,items);
					ipcbus_property_set_writer(n->operations_items,&w);
					ipcbus_writer_fini(&w);cJSON_Delete(items);
				}
			}
		}
	}
	netd_event(n,strcmp(state,"done")?"state-changed":"operation-complete",
		path,NULL,NULL);
	return 0;
}

int netd_operation_action(netd*n,const char*action,const char*target,
	const char*state,char*path,size_t size){
	return netd_operation_action_result(n,action,target,state,NULL,path,size);
}

int netd_operation(netd*n,const char*connection,const char*state,
	char*path,size_t size){
	return netd_operation_action(n,"connection",connection,state,path,size);
}

int netd_operation_finish(netd*n,netd_connection*connection,
	const char*state,const char*error){
	cJSON*value;
	ipcbus_writer w;
	int r;
	if(connection->operation_prop<0)return 0;
	if(connection->renew_pending&&connection->kernel_applied)
		netd_generation(n);
	value=cJSON_CreateObject();
	if(!value)return ENOMEM;
	cJSON_AddStringToObject(value,"epoch",n->epoch);
	cJSON_AddNumberToObject(value,"generation",(double)n->generation);
	cJSON_AddStringToObject(value,"state",state);
	cJSON_AddNumberToObject(value,"finished_ms",(double)net_now_ms());
	cJSON_AddStringToObject(value,"connection",connection->id);
	if(error&&*error){
		cJSON*detail=cJSON_CreateObject();
		cJSON_AddNumberToObject(detail,"code",EIO);
		cJSON_AddStringToObject(detail,"name","Failed");
		cJSON_AddStringToObject(detail,"message",error);
		cJSON_AddItemToObject(value,"error",detail);
	}
	ipcbus_writer_init(&w,NULL,0);net_json_write(&w,value);
	r=ipcbus_property_set_writer(connection->operation_prop,&w);
	ipcbus_writer_fini(&w);cJSON_Delete(value);
	if(r<0)return errno;
	connection->operation_prop=-1;
	connection->renew_pending=false;
	netd_event(n,"operation-complete",connection->operation,NULL,error);
	return 0;
}

int netd_start_connection(netd*n,netd_profile*profile,netd_link*link,
	bool automatic,char*operation,size_t size){
	netd_connection*existing=netd_connection_by_link(n,link->id);
	netd_connection*c=NULL;
	char operation_id[NETD_PATH_MAX];
	int r;
	if(existing){
		if(strcmp(existing->profile,profile->id))return EBUSY;
		snprintf(operation,size,"%s",existing->operation);
		return 0;
	}
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*old=&n->connections[i];
		if(!strcmp(old->state,"disconnected")&&
		   !strcmp(old->link,link->id)&&
		   !strcmp(old->profile,profile->id)){
			c=old;
			break;
		}
	}
	if(c){
		netd_validate_connection_reset(n,c);
		/* A cached lease survives a preemption, so reapply it at once. */
		strlcpy(c->state,"configuring",sizeof(c->state));
		strlcpy(c->stage,"link",sizeof(c->stage));
		c->reason[0]=0;
		c->last_error[0]=0;
		c->autoconnect=automatic;
		c->started_ms=net_now_ms();
		c->link_configured=false;
		c->ipv6_configured=false;
		c->configured=false;
		c->dhcp_started=false;
		c->kernel_applied=false;
		c->wifi_started=false;
		c->wifi_attempts=0;
		c->wifi_retry_ms=0;
		c->default4=c->default6=false;
	}else{
		if(n->nconnections>=ARRAY_SIZE(n->connections))return ENOSPC;
		c=&n->connections[n->nconnections++];
		memset(c,0,sizeof(*c));
		c->state_prop=c->events=c->operation_prop=-1;
		snprintf(c->id,sizeof(c->id),"c%08x",++n->next_connection);
		strlcpy(c->profile,profile->id,sizeof(c->profile));
		strlcpy(c->link,link->id,sizeof(c->link));
		strlcpy(c->state,"configuring",sizeof(c->state));
		strlcpy(c->stage,"link",sizeof(c->stage));
		c->autoconnect=automatic;
		c->started_ms=net_now_ms();
		if(netd_connection_create_objects(n,c))return errno;
		netd_validate_connection_reset(n,c);
	}
	link->managed=true;
	link->inhibited=false;
	strlcpy(link->connection,c->id,sizeof(link->connection));
	if(!c->lease_mtu&&!c->saved_mtu)
		(void)netd_mtu_state_load(link->id,&c->lease_mtu,&c->saved_mtu);
	if((r=netd_operation(n,c->id,"running",operation_id,sizeof(operation_id))))
		return r;
	strlcpy(c->operation,operation_id,sizeof(c->operation));
	if(operation)snprintf(operation,size,"%s",operation_id);
	netd_generation(n);
	netd_event(n,"state-changed",link->id,operation_id,NULL);
	return 0;
}

int netd_stop_connection(netd*n,netd_connection*connection,bool inhibit,
	char*operation,size_t size){
	netd_link*link=netd_link_find(n,connection->link);
	netd_profile*profile=netd_profile_find(n,connection->profile);
	netd_wifi*wifi=netd_wifi_by_link(n,connection->link);
	char operation_id[NETD_PATH_MAX];
	int r;
	netd_validate_connection_reset(n,connection);
	if(connection->wifi_started&&wifi&&profile&&
	   !strcmp(profile->type,"wifi"))
		(void)netd_wifi_disconnect(n,wifi);
	connection->wifi_started=false;
	connection->wifi_attempts=0;
	connection->wifi_retry_ms=0;
	if(link){
		if(link->present&&connection->ipv6_configured){
			cJSON*network=profile?cJSON_GetObjectItemCaseSensitive(
				profile->value,"network"):NULL;
			(void)set_ipv6(n,link,network,connection->route_metric,0,false);
		}
		netd_withdraw_connection(n,connection);
		link->managed=false;
		if(inhibit)link->inhibited=true;
		link->connection[0]=0;
	}
	if(connection->dhcp_started){
		netd_dhcp_stop_client(n,connection,true);
		connection->dhcp_started=false;
	}
	netd_connection_ref_clear(n,connection);
	strlcpy(connection->state,"disconnected",sizeof(connection->state));
	strlcpy(connection->stage,"done",sizeof(connection->stage));
	strlcpy(connection->reason,inhibit?"user":"link",sizeof(connection->reason));
	connection->default4=connection->default6=false;
	connection->kernel_applied=false;
	connection->configured=false;
	connection->link_configured=false;
	connection->ipv6_configured=false;
	/* Keep the lease, still valid, for a quick reapply after reconnecting. */
	if((r=netd_operation(n,connection->id,"done",operation_id,
		sizeof(operation_id))))return r;
	if(operation)snprintf(operation,size,"%s",operation_id);
	netd_generation(n);
	netd_publish_connections(n);
	netd_event(n,"state-changed",connection->link,operation_id,NULL);
	return 0;
}

int netd_withdraw_connection(netd*n,netd_connection*connection){
	netd_link*link=netd_link_find(n,connection->link);
	netd_profile*profile=netd_profile_find(n,connection->profile);
	cJSON*network=profile?cJSON_GetObjectItemCaseSensitive(profile->value,
		"network"):NULL;
	ipcbus_writer w;
	int r;
	if(!link||n->owner_id[0]==0)return 0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	kernel_object(&w,link);
	ipcbus_write_key(&w,"owner");ipcbus_write_string(&w,n->owner_id);
	ipcbus_write_map_end(&w);
	r=call_link(n,link,"Release",&w,NULL);
	ipcbus_writer_fini(&w);
	if(connection->lease_mtu||connection->saved_mtu){
		unsigned mtu=netd_mtu_restore(network,connection->saved_mtu);
		if(mtu&&mtu!=link->mtu)(void)set_lease_mtu(n,link,(int)mtu);
		connection->lease_mtu=0;
		connection->saved_mtu=0;
		(void)netd_mtu_state_clear(link->id);
	}
	return r;
}

int netd_dhcp_link_down(netd*n,netd_connection*c){
	int r=0,rr;
	if(c->renew_pending)
		r=netd_operation_finish(n,c,"failed",strerror(ENETDOWN));
	if(c->kernel_applied){
		rr=netd_withdraw_connection(n,c);
		if(!rr)c->kernel_applied=false;
		else if(!r)r=rr;
	}
	c->default4=c->default6=false;
	if(c->dhcp_started){
		rr=netd_dhcp_stop_client(n,c,false);
		if(!rr)c->dhcp_started=false;
		else if(!r)r=rr;
	}
	strlcpy(c->state,"configuring",sizeof(c->state));
	strlcpy(c->stage,"link",sizeof(c->stage));
	return r;
}

int netd_apply_connection(netd*n,netd_connection*connection,bool carrier_checked){
	netd_link*link=netd_link_find(n,connection->link);
	netd_profile*profile=netd_profile_find(n,connection->profile);
	cJSON*network;
	bool dhcp,has_static=false,snapshot=false,ra_default;
	unsigned metric,priority;
	uint64_t network_hash;
	netd_wifi*wifi=NULL;
	int r;
	if(!link||!link->present){
		strlcpy(connection->state,"disconnected",sizeof(connection->state));
		strlcpy(connection->reason,"link removed",sizeof(connection->reason));
		return ENODEV;
	}
	if(!connection->profile[0]){
		if(!link->carrier&&connection->kernel_applied){
			(void)netd_withdraw_connection(n,connection);
			connection->kernel_applied=false;
		}
		return 0;
	}
	if(!profile){
		strlcpy(connection->state,"disconnected",sizeof(connection->state));
		strlcpy(connection->reason,"profile removed",sizeof(connection->reason));
		return ENODEV;
	}
	network=cJSON_GetObjectItemCaseSensitive(profile->value,"network");
	metric=netd_profile_metric(n,profile,link);
	priority=profile->priority;
	ra_default=!net_json_bool(network,"never_default",false);
	network_hash=netd_json_hash(network);
	dhcp=netd_connection_dhcp(n,connection);
	if(!dhcp&&(connection->dhcp_started||connection->lease)){
		if((r=netd_dhcp_link_down(n,connection)))return r;
		cJSON_Delete(connection->lease);
		connection->lease=NULL;
		connection->lease_expire_ms=0;
		connection->lease_applied_id=0;
	}
	if(dhcp&&!carrier_checked&&link->carrier&&
	   (r=netd_link_refresh_carrier(n,link)))return r;
	if(dhcp&&!link->carrier&&(connection->kernel_applied||
	   connection->dhcp_started||connection->renew_pending))
		return netd_dhcp_link_down(n,connection);
	if(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(network,"addresses")))
		has_static=true;
	if(!strcmp(profile->type,"wifi")){
		bool authorized;
		uint64_t now=net_now_ms();
		if(!(wifi=netd_wifi_by_link(n,link->id)))return ENODEV;
		if(netd_wifi_blocked(n,wifi)){
			strlcpy(connection->last_error,"radio blocked",
				sizeof(connection->last_error));
			return EACCES;
		}
		authorized=netd_wifi_authorized(n,wifi);
		if(!authorized&&(!connection->wifi_started||
		   (!strcmp(wifi->state,"idle")&&now>=connection->wifi_retry_ms))){
			if(connection->wifi_attempts>=5){
				strlcpy(connection->state,"failed",sizeof(connection->state));
				strlcpy(connection->last_error,"Wi-Fi association failed",
					sizeof(connection->last_error));
				(void)netd_operation_finish(n,connection,"failed",
					connection->last_error);
				return 0;
			}
			r=netd_wifi_connect(n,wifi,profile->id);
			if(r&&r!=EBUSY){
				strlcpy(connection->last_error,strerror(r),
					sizeof(connection->last_error));
				return r;
			}
			connection->wifi_started=true;
			connection->wifi_attempts++;
			connection->wifi_retry_ms=now+((uint64_t)1000<<
				MIN(connection->wifi_attempts,5U));
			authorized=netd_wifi_authorized(n,wifi);
		}
		if(!authorized){
			if(connection->kernel_applied)
				(void)netd_withdraw_connection(n,connection);
			connection->kernel_applied=false;
			connection->lease_applied_id=0;
			connection->default4=connection->default6=false;
			if(connection->dhcp_started){
				if((r=netd_dhcp_stop_client(n,connection,false)))return r;
				connection->dhcp_started=false;
			}
			strlcpy(connection->state,"connecting",sizeof(connection->state));
			strlcpy(connection->stage,"wifi",sizeof(connection->stage));
			return 0;
		}
		connection->wifi_started=true;
		connection->wifi_attempts=0;
	}
	/* Static resources do not need a carrier; only DHCP needs the link up. */
	if(!link->carrier&&dhcp)return netd_dhcp_link_down(n,connection);
	if(!connection->link_configured){
		if((r=set_link(n,link,network)))return r;
		connection->link_configured=true;
		snapshot=true;
	}
	if(!connection->ipv6_configured||connection->route_metric!=metric||
	   connection->route_priority!=priority||connection->ra_default!=ra_default||
	   connection->ipv6_network_hash!=network_hash){
		if((r=set_ipv6(n,link,network,metric,priority,ra_default)))return r;
		if(connection->route_metric!=metric||connection->route_priority!=priority)
			connection->applied_network_hash=0;
		connection->route_metric=metric;
		connection->route_priority=priority;
		connection->ra_default=ra_default;
		connection->ipv6_network_hash=network_hash;
		connection->ipv6_configured=true;
		snapshot=true;
	}
	if(dhcp){
		if(!connection->configured){
			if((r=netd_dhcp_configure(n)))return r;
			connection->configured=true;
		}
		if(!connection->dhcp_started){
			r=netd_dhcp_start_client(n,connection);
			if(!r){
				connection->dhcp_started=true;
				strlcpy(connection->stage,"address",sizeof(connection->stage));
			}else if(!connection->lease||
				connection->lease_expire_ms<=net_now_ms())return r;
		}
		if(connection->lease&&connection->lease_expire_ms>net_now_ms()){
			uint64_t hash=netd_json_hash(connection->lease);
			uint64_t acquired=net_json_i64(connection->lease,"acquired_ms",0,0,INT64_MAX);
			uint32_t id=net_json_i64(connection->lease,"id",0,0,UINT32_MAX);
			bool fresh=id&&(connection->lease_applied_id!=id||
				connection->lease_acquired_ms!=acquired);
			if(!connection->kernel_applied||
			   fresh||
			   connection->lease_applied_hash!=hash||
			   connection->applied_network_hash!=network_hash){
				if((r=apply_connection(n,connection,link,profile->value)))
					return r;
				connection->kernel_applied=true;
				connection->lease_acquired_ms=acquired;
				connection->lease_applied_id=id;
				connection->lease_applied_hash=hash;
				connection->applied_network_hash=network_hash;
				snapshot=true;
				if(fresh){
					netd_generation(n);
					connection->renew_pending=false;
				}
			}
			strlcpy(connection->state,"connected",sizeof(connection->state));
			strlcpy(connection->stage,"done",sizeof(connection->stage));
			if(!connection->renew_pending)
				(void)netd_operation_finish(n,connection,"done",NULL);
		}else if(!has_static){
			strlcpy(connection->state,"configuring",sizeof(connection->state));
		}
	}else{
		if(!connection->kernel_applied||connection->applied_network_hash!=network_hash){
			if((r=apply_connection(n,connection,link,profile->value)))return r;
			connection->kernel_applied=true;
			connection->applied_network_hash=network_hash;
			snapshot=true;
		}
		strlcpy(connection->state,"connected",sizeof(connection->state));
		strlcpy(connection->stage,"done",sizeof(connection->stage));
		(void)netd_operation_finish(n,connection,"done",NULL);
	}
	if(snapshot)(void)netd_snapshot(n);
	return 0;
}

int netd_reconcile(netd*n){
	int r=0;
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		if(!strcmp(c->state,"disconnected"))continue;
		if(c->lease_expire_ms&&c->lease_expire_ms<=net_now_ms()){
			(void)netd_withdraw_connection(n,c);
			c->kernel_applied=false;
			cJSON_Delete(c->lease);c->lease=NULL;
			c->lease_expire_ms=0;
			c->default4=c->default6=false;
			strlcpy(c->state,"configuring",sizeof(c->state));
			strlcpy(c->reason,"lease expired",sizeof(c->reason));
			continue;
		}
		int rr=netd_apply_connection(n,c,false);
		if(rr&&rr!=ENODEV){
			r=rr;
			strlcpy(c->state,"failed",sizeof(c->state));
			strlcpy(c->reason,"apply failed",sizeof(c->reason));
			strlcpy(c->last_error,strerror(rr),sizeof(c->last_error));
			(void)netd_operation_finish(n,c,"failed",c->last_error);
		}
	}
	for(size_t i=0;i<n->nlinks;i++){
		netd_link*link=&n->links[i];
		netd_profile*profile;
		cJSON*value;
		char operation[NETD_PATH_MAX];
		if(!link->present||link->inhibited||netd_connection_by_link(n,link->id))
			continue;
		if(!(value=netd_profile_for_link(n,link)))continue;
		profile=netd_profile_find(n,net_json_string(value,"id",""));
		if(profile&&netd_start_connection(n,profile,link,true,operation,
			sizeof(operation))){
			link->inhibited=true;
		}else if(profile){
			netd_connection*c=netd_connection_by_link(n,link->id);
			if(c)(void)netd_apply_connection(n,c,false);
		}
	}
	netd_tether_reconcile(n);
	netd_publish_network(n);
	return r;
}
