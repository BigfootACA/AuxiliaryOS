/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "net-bus"
#include<kernel/ns/capable.h>
#include<defines.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/shmem.h>
#include<kernel/net/event.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/masquerade.h>
#include<kernel/net/ipv6.h>
#include <kernel/ns/capable.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<net/if_arp.h>
#include<stdio.h>
#include"network-bus.h"

#define NET_BUS_OWNERS_MAX 32U

struct net_bus_owner{
	struct net_bus_owner*next;
	char id[41];
	uint64_t bus;
	ipcbus_kwatch*watch;
};

struct net_bus_link*net_bus_links;
uint64_t net_bus_generation=1;
bool net_bus_ready;
mutex net_bus_config_lock=mutex_initiator("net-bus-config");

mutex net_bus_lock=mutex_initiator("network-ipcbus");
static struct net_bus_owner*net_bus_owners;
static uint64_t net_bus_next_owner=1;
static ipcbus_kchannel*net_bus_events;
static ipcbus_kproperty*net_bus_version_prop;
static ipcbus_kproperty*net_bus_generation_prop;
static ipcbus_kproperty*net_bus_links_prop;
static ipcbus_kproperty*net_bus_state_prop;
static ipcbus_kmethod*net_bus_snapshot_method;
static ipcbus_kmethod*net_bus_sockets_method;
static ipcbus_kmethod*net_bus_acquire_method;
static ipcbus_kmethod*net_bus_release_method;
static ipcbus_kmethod*net_bus_route_method;
static ipcbus_kmethod*net_bus_masquerade_method;
static bool net_bus_prepared;
static mutex net_bus_prepare_lock=mutex_initiator("net-bus-prepare");

static struct net_bus_link*net_bus_find_dev_locked(net_device*dev){
	struct net_bus_link*link;
	for(link=net_bus_links;link;link=link->next)if(link->dev==dev)return link;
	return NULL;
}

static struct net_bus_link*net_bus_find_dev(net_device*dev){
	struct net_bus_link*link;
	mutex_lock_uninterruptible(&net_bus_lock);
	link=net_bus_find_dev_locked(dev);
	if(link)link->refs++;
	mutex_unlock(&net_bus_lock);
	return link;
}

void net_bus_link_put(struct net_bus_link*link){
	if(!link)return;
	mutex_lock_uninterruptible(&net_bus_lock);
	WARN_ON(!link->refs);
	if(link->refs&&!--link->refs&&link->removed){
		netdev_put(link->dev);
		mutex_unlock(&net_bus_lock);
		free(link);
		return;
	}
	mutex_unlock(&net_bus_lock);
}

int net_bus_link_find(
	ipcbus_view request,net_device**dev,struct net_bus_link**link
){
	ipcbus_view kernel=ipcbus_view_get(request,"kernel");
	const char*id=net_bus_arg_string(request,"link",NULL);
	int64_t ifindex,incarnation;
	struct net_bus_link*found=NULL;
	net_device*device;
	if(!net_bus_arg_int(kernel,"ifindex",1,UINT32_MAX,&ifindex)||
	   !net_bus_arg_int(kernel,"incarnation",1,UINT32_MAX,&incarnation))
		return EINVAL;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(struct net_bus_link*it=net_bus_links;it;it=it->next)
		if(it->ifindex==(uint32_t)ifindex){
			found=it;
			break;
		}
	if(!found||found->removed||found->incarnation!=(uint32_t)incarnation||
	   (id&&strcmp(id,found->id))){
		mutex_unlock(&net_bus_lock);
		return ESTALE;
	}
	found->refs++;
	device=netdev_get(found->dev);
	mutex_unlock(&net_bus_lock);
	if(!device){
		net_bus_link_put(found);
		return ENODEV;
	}
	if(dev)*dev=device;
	else netdev_put(device);
	if(link)*link=found;
	return 0;
}

void net_bus_generation_bump(void){
	uint64_t value=__atomic_add_fetch(
		&net_bus_generation,1,__ATOMIC_ACQ_REL
	);
	if(value>INT64_MAX)value=net_bus_generation=1;
	if(net_bus_generation_prop){
		int64_t generation=value;
		(void)ipcbus_kproperty_set(
			net_bus_generation_prop,&generation,sizeof(generation)
		);
	}
}

bool net_bus_boot_time_ms(uint64_t*value){
	if(!value||!timer_is_initialized())return false;
	*value=timer_read_milliseconds();
	return true;
}

static int net_bus_version_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_int(w,NET_BUS_VERSION);
	return 0;
}

static int net_bus_generation_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_int(w,__atomic_load_n(&net_bus_generation,__ATOMIC_ACQUIRE));
	return 0;
}

void net_bus_write_kernel(ipcbus_writer*w,const net_device*dev){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ifindex");
	ipcbus_write_int(w,dev->ifindex);
	ipcbus_write_key(w,"incarnation");
	ipcbus_write_int(w,dev->incarnation);
	ipcbus_write_map_end(w);
}

static const char*net_bus_link_kind(const net_device*dev){
	if(dev->ops->link_kind)return dev->ops->link_kind;
	if(dev->type==ARPHRD_LOOPBACK)return "loopback";
	if(dev->wireless)return "wifi";
	if(dev->type==ARPHRD_ETHER)return "ethernet";
	if(dev->type==ARPHRD_PPP)return "ppp";
	if(dev->type==ARPHRD_IEEE80211||
	   dev->type==ARPHRD_IEEE80211_RADIOTAP)return "wifi";
	return "unknown";
}

void net_bus_write_link_info(
	ipcbus_writer*w,const struct net_bus_link*link
){
	const net_device*dev=link->dev;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"id");
	ipcbus_write_string(w,link->id);
	ipcbus_write_key(w,"kernel");
	net_bus_write_kernel(w,dev);
	ipcbus_write_key(w,"name");
	ipcbus_write_string(w,dev->name);
	ipcbus_write_key(w,"kind");
	ipcbus_write_string(w,net_bus_link_kind(dev));
	if(dev->usb){
		ipcbus_write_key(w,"transport");
		ipcbus_write_string(w,"usb");
	}
	ipcbus_write_key(w,"hardware");
	ipcbus_write_blob(w,dev->dev_addr,dev->addr_len);
	ipcbus_write_map_end(w);
}

void net_bus_write_link_state(
	ipcbus_writer*w,const struct net_bus_link*link
){
	const net_device*dev=link->dev;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"admin_up");
	ipcbus_write_bool(w,!!(dev->flags&NETDEV_F_UP));
	ipcbus_write_key(w,"carrier");
	ipcbus_write_bool(w,!!(dev->flags&NETDEV_F_RUNNING));
	ipcbus_write_key(w,"mtu");
	ipcbus_write_int(w,dev->mtu);
	ipcbus_write_key(w,"flags");
	ipcbus_write_int(w,dev->flags);
	if(dev->speed!=NETDEV_SPEED_UNKNOWN){
		ipcbus_write_key(w,"speed");
		ipcbus_write_int(w,dev->speed);
	}
	if(dev->duplex!=NETDEV_DUPLEX_UNKNOWN){
		ipcbus_write_key(w,"duplex");
		ipcbus_write_string(w,dev->duplex?"full":"half");
	}
	ipcbus_write_key(w,"rx_bytes");
	ipcbus_write_int(w,MIN(dev->stats.rx_bytes,(uint64_t)INT64_MAX));
	ipcbus_write_key(w,"tx_bytes");
	ipcbus_write_int(w,MIN(dev->stats.tx_bytes,(uint64_t)INT64_MAX));
	ipcbus_write_map_end(w);
}

void net_bus_write_address(ipcbus_writer*w,unsigned family,
	const char*address,unsigned prefix,const char*origin,const char*owner,
	uint64_t preferred,uint64_t valid,bool usable){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"family");
	ipcbus_write_int(w,family);
	ipcbus_write_key(w,"address");
	ipcbus_write_string(w,address);
	ipcbus_write_key(w,"prefix");
	ipcbus_write_int(w,prefix);
	ipcbus_write_key(w,"origin");
	ipcbus_write_string(w,origin);
	if(!usable){
		ipcbus_write_key(w,"usable");
		ipcbus_write_bool(w,false);
	}
	if(owner&&owner[0]){
		ipcbus_write_key(w,"owner");
		ipcbus_write_string(w,owner);
	}
	if(preferred){
		ipcbus_write_key(w,"preferred_until_ms");
		ipcbus_write_int(w,preferred);
	}
	if(valid){
		ipcbus_write_key(w,"valid_until_ms");
		ipcbus_write_int(w,valid);
	}
	ipcbus_write_map_end(w);
}

void net_bus_write_route(ipcbus_writer*w,unsigned family,
	const char*destination,const char*gateway,const char*source,
	unsigned prefix,unsigned metric,unsigned priority,const char*origin,
	const char*owner,uint64_t valid){
	char cidr[80];
	snprintf(cidr,sizeof(cidr),"%s/%u",destination,prefix);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"family");
	ipcbus_write_int(w,family);
	ipcbus_write_key(w,"destination");
	ipcbus_write_string(w,cidr);
	if(gateway&&gateway[0]){
		ipcbus_write_key(w,"gateway");
		ipcbus_write_string(w,gateway);
	}
	if(source&&source[0]){
		ipcbus_write_key(w,"source");
		ipcbus_write_string(w,source);
	}
	ipcbus_write_key(w,"metric");
	ipcbus_write_int(w,metric);
	if(!prefix&&priority){
		ipcbus_write_key(w,"priority");
		ipcbus_write_int(w,priority);
	}
	ipcbus_write_key(w,"origin");
	ipcbus_write_string(w,origin);
	if(owner&&owner[0]){
		ipcbus_write_key(w,"owner");
		ipcbus_write_string(w,owner);
	}
	if(valid){
		ipcbus_write_key(w,"valid_until_ms");
		ipcbus_write_int(w,valid);
	}
	ipcbus_write_map_end(w);
}

void net_bus_write_error(ipcbus_writer*w,const char*name,
	const char*message){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"code");
	ipcbus_write_int(w,EIO);
	ipcbus_write_key(w,"name");
	ipcbus_write_string(w,name?: "org.auxiliary.Network.Error.Failed");
	ipcbus_write_key(w,"message");
	ipcbus_write_string(w,message?: "network operation failed");
	ipcbus_write_map_end(w);
}

static size_t net_bus_links_acquire(
	struct net_bus_link**links,size_t capacity
){
	size_t count=0;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(struct net_bus_link*link=net_bus_links;
	    link&&count<capacity;link=link->next){
		link->refs++;
		links[count++]=link;
	}
	mutex_unlock(&net_bus_lock);
	return count;
}

static void net_bus_links_release(
	struct net_bus_link**links,size_t count
){
	for(size_t i=0;i<count;i++)net_bus_link_put(links[i]);
}

static void net_bus_write_links(ipcbus_writer*w){
	struct net_bus_link*links[NET_BUS_LINKS_MAX];
	size_t count=net_bus_links_acquire(links,ARRAY_SIZE(links));
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++){
		struct net_bus_link*link=links[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"id");
		ipcbus_write_string(w,link->id);
		ipcbus_write_key(w,"kernel");
		net_bus_write_kernel(w,link->dev);
		ipcbus_write_key(w,"name");
		ipcbus_write_string(w,link->dev->name);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	net_bus_links_release(links,count);
}

static int net_bus_links_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	net_bus_write_links(w);
	return 0;
}

static bool net_bus_ipv6_loopback(const struct in6_addr*address){
	for(unsigned i=0;i<15;i++)if(address->s6_addr[i])return false;
	return address->s6_addr[15]==1;
}

static int net_bus_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	bool configured4=false,configured6=false;
	size_t total=0,count=0;
	ipv4_address_info*v4=NULL;
	ipv6_address_info*v6=NULL;
	(void)read;(void)priv;
	if(!ipv4_address_snapshot(NULL,0,NULL,&total)&&total){
		if((v4=calloc(total,sizeof(*v4)))&&
		   !ipv4_address_snapshot(v4,total,&count,NULL))
			for(size_t i=0;i<count;i++){
				net_device*dev=netdev_get_by_index(v4[i].ifindex);
				if(dev){
					if(!(dev->flags&NETDEV_F_LOOPBACK)&&
					   v4[i].address!=htonl(INADDR_LOOPBACK))
						configured4=true;
					netdev_put(dev);
				}
			}
	}
	free(v4);
	total=count=0;
	if(!ipv6_address_snapshot(NULL,0,NULL,&total)&&total){
		if((v6=calloc(total,sizeof(*v6)))&&
		   !ipv6_address_snapshot(v6,total,&count,NULL))
			for(size_t i=0;i<count;i++){
				net_device*dev=netdev_get_by_index(v6[i].ifindex);
				if(dev){
					if(!(dev->flags&NETDEV_F_LOOPBACK)&&
					   !ipv6_address_unspecified(&v6[i].address)&&
					   !net_bus_ipv6_loopback(&v6[i].address))
						configured6=true;
					netdev_put(dev);
				}
			}
	}
	free(v6);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"configured4");
	ipcbus_write_bool(w,configured4);
	ipcbus_write_key(w,"configured6");
	ipcbus_write_bool(w,configured6);
	ipcbus_write_map_end(w);
	return 0;
}

static void net_bus_write_snapshot(ipcbus_writer*w){
	struct net_bus_link*links[NET_BUS_LINKS_MAX];
	size_t count=net_bus_links_acquire(links,ARRAY_SIZE(links));
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,__atomic_load_n(&net_bus_generation,__ATOMIC_ACQUIRE));
	ipcbus_write_key(w,"links");
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++){
		struct net_bus_link*link=links[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"info");
		net_bus_write_link_info(w,link);
		ipcbus_write_key(w,"state");
		net_bus_write_link_state(w,link);
		ipcbus_write_key(w,"addresses");
		net_bus_write_addresses(w,link);
		ipcbus_write_key(w,"routes");
		net_bus_write_routes(w,link);
		ipcbus_write_key(w,"neighbours");
		net_bus_write_neighbours(w,link);
		ipcbus_write_key(w,"ra_dns");
		net_bus_write_ra_dns(w,link);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	net_bus_links_release(links,count);
}

static int net_bus_snapshot_call(ipcbus_kcall*call,void*priv){
	ipcbus_writer data,reply;
	const void*encoded;
	size_t length;
	file*fo=NULL;
	shmem_kmapping*map=NULL;
	void*address=NULL;
	int r;
	(void)priv;
	ipcbus_writer_init(&data,NULL,0);
	net_bus_write_snapshot(&data);
	if((r=ipcbus_writer_finish(&data,&encoded,&length)))goto out;
	if((r=shmem_file_create("network-snapshot",length,
		FILE_READ|FILE_WRITE,&fo)))goto out;
	shmem_allow_sealing(fo);
	if((r=shmem_add_seals(fo,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|
		SHMEM_SEAL_SEAL)))goto out;
	if((r=shmem_kmap(fo,0,length,true,&map,&address)))goto out;
	memcpy(address,encoded,length);
	shmem_kunmap(map);
	map=NULL;
	ipcbus_writer_init(&reply,NULL,0);
	ipcbus_write_map_begin(&reply);
	ipcbus_write_key(&reply,"generation");
	ipcbus_write_int(&reply,
		__atomic_load_n(&net_bus_generation,__ATOMIC_ACQUIRE));
	ipcbus_write_key(&reply,"data");
	ipcbus_write_shm(&reply,0,0,length,false);
	ipcbus_write_key(&reply,"size");
	ipcbus_write_int(&reply,length);
	ipcbus_write_key(&reply,"version");
	ipcbus_write_int(&reply,1);
	ipcbus_write_map_end(&reply);
	if(!(r=ipcbus_writer_finish(&reply,&encoded,&length)))
		r=ipcbus_kcall_reply_files(call,encoded,length,&fo,1);
	ipcbus_writer_fini(&reply);
out:
	if(map)shmem_kunmap(map);
	if(fo)file_unref(fo);
	ipcbus_writer_fini(&data);
	return net_bus_status(r);
}

bool net_bus_arg_int(ipcbus_view view,const char*name,
	int64_t min,int64_t max,int64_t*out){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(view,name),&value))return false;
	if(value<min||value>max)return false;
	if(out)*out=value;
	return true;
}

const char*net_bus_arg_string(ipcbus_view view,const char*name,
	size_t*length){
	ipcbus_view value=ipcbus_view_get(view,name);
	size_t size=0;
	const char*text=ipcbus_view_string(value,&size);
	if(text&&length)*length=size;
	return text;
}

bool net_bus_arg_bool(ipcbus_view view,const char*name,bool*out){
	bool value;
	if(!ipcbus_view_bool(ipcbus_view_get(view,name),&value))return false;
	if(out)*out=value;
	return true;
}

int net_bus_parse_ipv4(const char*text,uint32_t*address){
	uint8_t bytes[4];
	if(!text||!address)return EINVAL;
	for(unsigned i=0;i<4;i++){
		unsigned value=0,digits=0;
		while(*text>='0'&&*text<='9'){
			if(++digits>3)return EINVAL;
			value=value*10U+(unsigned)(*text++-'0');
		}
		if(!digits||value>255)return EINVAL;
		bytes[i]=(uint8_t)value;
		if(i!=3){
			if(*text++!='.')return EINVAL;
		}else if(*text)return EINVAL;
	}
	memcpy(address,bytes,sizeof(bytes));
	return 0;
}

int net_bus_parse_cidr4(const char*text,uint32_t*address,unsigned*prefix){
	char copy[40];
	char*slash;
	unsigned value=0;
	size_t length;
	int r;
	if(!text||(length=strlen(text))>=sizeof(copy))return EINVAL;
	memcpy(copy,text,length+1);
	slash=strchr(copy,'/');
	if(slash){
		*slash++=0;
		if(!*slash)return EINVAL;
		for(const char*at=slash;*at;at++){
			if(*at<'0'||*at>'9')return EINVAL;
			value=value*10U+(unsigned)(*at-'0');
			if(value>32)return EINVAL;
		}
	}else value=32;
	if((r=net_bus_parse_ipv4(copy,address)))return r;
	if(prefix)*prefix=value;
	return 0;
}

static int net_bus_hex4(const char*text,unsigned*value){
	unsigned result=0,digits=0;
	for(;*text;text++){
		unsigned digit;
		if(*text>='0'&&*text<='9')digit=(unsigned)(*text-'0');
		else if(*text>='a'&&*text<='f')digit=(unsigned)(*text-'a'+10);
		else if(*text>='A'&&*text<='F')digit=(unsigned)(*text-'A'+10);
		else break;
		if(++digits>4)return EINVAL;
		result=(result<<4)|digit;
	}
	if(!digits)return EINVAL;
	*value=result;
	return 0;
}

int net_bus_parse_ipv6(const char*text,struct in6_addr*address){
	uint16_t groups[8]={0};
	unsigned count=0;
	int compressed=-1;
	const char*at=text;
	if(!text||!address)return EINVAL;
	if(at[0]==':'){
		if(at[1]!=':')return EINVAL;
		compressed=0;
		at+=2;
		if(!*at)goto finish;
	}
	while(*at){
		const char*end=at;
		const char*dot;
		while(*end&&*end!=':')end++;
		if(count>=8)return EINVAL;
		dot=memchr(at,'.',(size_t)(end-at));
		if(dot){
			uint32_t v4;
			char tail[16];
			size_t length=(size_t)(end-at);
			if(length>=sizeof(tail)||count+2>8)return EINVAL;
			memcpy(tail,at,length);
			tail[length]=0;
			if(net_bus_parse_ipv4(tail,&v4))return EINVAL;
			groups[count++]=(uint16_t)(v4>>16);
			groups[count++]=(uint16_t)v4;
		}else{
			char part[5];
			size_t length=(size_t)(end-at);
			unsigned value;
			if(length>4)return EINVAL;
			memcpy(part,at,length);
			part[length]=0;
			if(net_bus_hex4(part,&value))return EINVAL;
			groups[count++]=(uint16_t)value;
		}
		if(!*end)break;
		if(end[1]==':'){
			if(compressed>=0)return EINVAL;
			compressed=(int)count;
			at=end+2;
			if(!*at)break;
		}else at=end+1;
	}
finish:
	if(compressed>=0){
		unsigned tail=8-count;
		if(!tail)return EINVAL;
		memmove(groups+compressed+tail,groups+compressed,
			(count-(unsigned)compressed)*sizeof(groups[0]));
		memset(groups+compressed,0,tail*sizeof(groups[0]));
		count=8;
	}
	if(count!=8)return EINVAL;
	for(unsigned i=0;i<8;i++){
		address->s6_addr[i*2]=(uint8_t)(groups[i]>>8);
		address->s6_addr[i*2+1]=(uint8_t)groups[i];
	}
	return 0;
}

int net_bus_parse_cidr6(const char*text,struct in6_addr*address,
	unsigned*prefix){
	char copy[80];
	char*slash;
	unsigned value=0;
	size_t length;
	int r;
	if(!text||(length=strlen(text))>=sizeof(copy))return EINVAL;
	memcpy(copy,text,length+1);
	slash=strchr(copy,'/');
	if(slash){
		*slash++=0;
		if(!*slash)return EINVAL;
		for(const char*at=slash;*at;at++){
			if(*at<'0'||*at>'9')return EINVAL;
			value=value*10U+(unsigned)(*at-'0');
			if(value>128)return EINVAL;
		}
	}else value=128;
	if((r=net_bus_parse_ipv6(copy,address)))return r;
	for(unsigned bit=value;bit<128;bit++)
		address->s6_addr[bit/8]&=~(uint8_t)(0x80U>>(bit%8));
	if(prefix)*prefix=value;
	return 0;
}

void net_bus_format_ipv4(uint32_t address,char*text,size_t size){
	const uint8_t*bytes=(const uint8_t*)&address;
	snprintf(text,size,"%u.%u.%u.%u",bytes[0],bytes[1],bytes[2],bytes[3]);
}

void net_bus_format_ipv6(const struct in6_addr*address,
	char*text,size_t size){
	uint16_t groups[8];
	unsigned best=8,best_length=0;
	size_t used=0;
	for(unsigned i=0;i<8;i++)
		groups[i]=((uint16_t)address->s6_addr[i*2]<<8)|
			address->s6_addr[i*2+1];
	for(unsigned i=0;i<8;){
		unsigned start,end;
		if(groups[i]){
			i++;
			continue;
		}
		start=i;
		while(i<8&&!groups[i])i++;
		end=i;
		if(end-start>best_length){
			best=start;
			best_length=end-start;
		}
	}
	if(best_length<2)best=8;
	for(unsigned i=0;i<8;i++){
		if(i==best){
			if(used<size)used+=snprintf(text+used,size-used,"::");
			i+=best_length-1;
			continue;
		}
		if(used&&text[used-1]!=':'&&used<size)
			used+=snprintf(text+used,size-used,":");
		if(used<size)used+=snprintf(text+used,size-used,"%x",groups[i]);
	}
	if(!used&&size)snprintf(text,size,"::");
}

static void net_bus_event(const char*kind,const char*link){
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!net_bus_events)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,
		__atomic_load_n(&net_bus_generation,__ATOMIC_ACQUIRE));
	ipcbus_write_key(&w,"kind");
	ipcbus_write_string(&w,kind);
	if(link){
		ipcbus_write_key(&w,"link");
		ipcbus_write_string(&w,link);
	}
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kchannel_send(net_bus_events,data,length);
	ipcbus_writer_fini(&w);
}

void net_bus_link_changed(net_device*dev,const char*kind){
	struct net_bus_link*link;
	if(!dev||!(link=net_bus_find_dev(dev)))return;
	net_bus_generation_bump();
	net_bus_event(kind,link->id);
	net_bus_link_put(link);
}

static void net_bus_network_event(const netdev_event*event){
	struct net_bus_link*link;
	if(!net_bus_ready||!event||!event->dev)return;
	if(event->type==NETDEV_EVENT_ADD){
		if(net_bus_link_create(event->dev,NULL))return;
		net_bus_generation_bump();
		link=net_bus_find_dev(event->dev);
		net_bus_event("added",link?link->id:NULL);
		net_bus_link_put(link);
		return;
	}
	link=net_bus_find_dev(event->dev);
	if(!link)return;
	if(event->type==NETDEV_EVENT_REMOVE){
		net_bus_generation_bump();
		net_bus_event("removed",link->id);
		net_bus_link_objects_remove(link);
		net_bus_link_put(link);
		return;
	}
	net_bus_link_put(link);
	net_bus_link_changed(event->dev,event->kind?: "link");
}

static netdev_event_observer net_bus_observer={
	.name="network-ipcbus",
	.event=net_bus_network_event,
};
REGISTER_NETDEV_EVENT_OBSERVER(network_ipcbus,net_bus_observer);

static void net_bus_owner_remove(struct net_bus_owner*owner){
	struct net_bus_link*links[NET_BUS_LINKS_MAX];
	size_t count;
	if(!owner)return;
	mutex_lock_uninterruptible(&net_bus_config_lock);
	ipv4_masquerade_stop(net_bus_owner_token(owner->id));
	mutex_unlock(&net_bus_config_lock);
	count=net_bus_links_acquire(links,ARRAY_SIZE(links));
	for(size_t i=0;i<count;i++)
		net_bus_resources_remove(links[i],owner->id);
	net_bus_links_release(links,count);
}

static void net_bus_owner_unlink(struct net_bus_owner*owner){
	if(!owner)return;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(struct net_bus_owner**at=&net_bus_owners;*at;at=&(*at)->next)
		if(*at==owner){
			*at=owner->next;
			owner->next=NULL;
			break;
		}
	mutex_unlock(&net_bus_lock);
}

static void net_bus_owner_gone(uint64_t bus,void*priv){
	struct net_bus_owner*owner=priv;
	(void)bus;
	net_bus_owner_unlink(owner);
	net_bus_owner_remove(owner);
	ipcbus_kwatch_cancel(owner->watch);
	free(owner);
}

void net_bus_owners_gone(uint64_t bus){
	struct net_bus_owner*owners=NULL;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(struct net_bus_owner**at=&net_bus_owners;*at;){
		struct net_bus_owner*owner=*at;
		if(owner->bus!=bus){
			at=&owner->next;
			continue;
		}
		*at=owner->next;
		owner->next=owners;
		owners=owner;
	}
	mutex_unlock(&net_bus_lock);
	while(owners){
		struct net_bus_owner*owner=owners;
		owners=owners->next;
		net_bus_owner_remove(owner);
		ipcbus_kwatch_cancel(owner->watch);
		free(owner);
	}
}

int net_bus_owner_check(ipcbus_kcall*call,const char*owner){
	uint64_t bus=ipcbus_kcall_bus(call);
	struct net_bus_owner*it;
	bool matches=false;
	if(!owner)return -EINVAL;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(it=net_bus_owners;it;it=it->next)
		if(!strcmp(it->id,owner)){
			matches=it->bus==bus;
			break;
		}
	mutex_unlock(&net_bus_lock);
	return matches?0:-EACCES;
}

bool net_bus_admin(ipcbus_kcall*call){
	return ipcbus_kcall_capable(call,NS_CAP_NET_ADMIN);
}

uint64_t net_bus_owner_token(const char*owner){
	uint64_t hash=UINT64_C(1469598103934665603);
	if(!owner)return 0;
	while(*owner){
		hash^=(uint8_t)*owner++;
		hash*=UINT64_C(1099511628211);
	}
	return hash?:1;
}

static int net_bus_acquire_call(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*label=net_bus_arg_string(request,"label",NULL);
	struct net_bus_owner*owner;
	ipcbus_writer w;
	const void*data;
	size_t length;
	unsigned count=0;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if(!label||!label[0]||strlen(label)>64)return -EINVAL;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(owner=net_bus_owners;owner;owner=owner->next)count++;
	if(count>=NET_BUS_OWNERS_MAX){
		mutex_unlock(&net_bus_lock);
		return -ENOSPC;
	}
	if(!(owner=zalloc(sizeof(*owner)))){
		mutex_unlock(&net_bus_lock);
		return -ENOMEM;
	}
	snprintf(owner->id,sizeof(owner->id),"o%016llx",
		(unsigned long long)net_bus_next_owner++);
	owner->bus=ipcbus_kcall_bus(call);
	owner->next=net_bus_owners;
	net_bus_owners=owner;
	mutex_unlock(&net_bus_lock);
	if((r=ipcbus_kcall_watch_bus(call,net_bus_owner_gone,owner,
		&owner->watch)))goto fail;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"owner");
	ipcbus_write_string(&w,owner->id);
	ipcbus_write_map_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&length)))
		r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return net_bus_status(r);
fail:
	mutex_lock_uninterruptible(&net_bus_lock);
	for(struct net_bus_owner**at=&net_bus_owners;*at;at=&(*at)->next)
		if(*at==owner){
			*at=owner->next;
			break;
		}
	mutex_unlock(&net_bus_lock);
	free(owner);
	return net_bus_status(r);
}

static int net_bus_release_call(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*id=net_bus_arg_string(request,"owner",NULL);
	struct net_bus_owner*owner=NULL;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if((r=net_bus_owner_check(call,id)))return r;
	mutex_lock_uninterruptible(&net_bus_lock);
	for(struct net_bus_owner**at=&net_bus_owners;*at;at=&(*at)->next)
		if(!strcmp((*at)->id,id)){
			owner=*at;
			*at=owner->next;
			break;
		}
	mutex_unlock(&net_bus_lock);
	if(!owner)return -ENOENT;
	net_bus_owner_remove(owner);
	ipcbus_kwatch_cancel(owner->watch);
	free(owner);
	return 0;
}

int net_bus_links_init(void){
	net_device_info*devices=NULL;
	size_t total=0,count=0;
	int r=0;
	if(netdev_snapshot(NULL,0,NULL,&total)||!total)return 0;
	devices=calloc(total,sizeof(*devices));
	if(!devices)return ENOMEM;
	if((r=netdev_snapshot(devices,total,&count,NULL)))goto out;
	for(size_t i=0;i<count;i++){
		net_device*dev=netdev_get_by_index(devices[i].ifindex);
		if(!dev)continue;
		r=net_bus_link_create(dev,NULL);
		netdev_put(dev);
		if(r&&r!=EEXIST)goto out;
	}
out:
	free(devices);
	return r;
}

static int net_bus_init(void){
	int r;
#define NET_BUS_CREATE(_what,_call) do{ \
	r=(_call); \
	if(r){log_error("network ipcbus: %s: %s",_what,strerror(r));goto fail;} \
}while(0)
	mutex_lock_uninterruptible(&net_bus_prepare_lock);
	if(net_bus_prepared){mutex_unlock(&net_bus_prepare_lock);return 0;}
	NET_BUS_CREATE("Version",ipcbus_kproperty_create_lazy(NET_BUS_PATH,"Version",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_version_read,NULL,
		&net_bus_version_prop));
	NET_BUS_CREATE("Generation",ipcbus_kproperty_create_lazy(NET_BUS_PATH,"Generation",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_generation_read,NULL,
		&net_bus_generation_prop));
	NET_BUS_CREATE("Links",ipcbus_kproperty_create_lazy(NET_BUS_PATH,"Links",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_links_read,NULL,
		&net_bus_links_prop));
	NET_BUS_CREATE("State",ipcbus_kproperty_create_lazy(NET_BUS_PATH,"State",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,net_bus_state_read,NULL,
		&net_bus_state_prop));
	NET_BUS_CREATE("Events",ipcbus_kchannel_create_mode(NET_BUS_PATH,"Events",IPCBUS_SYSTEM_ONLY|0444,
		&net_bus_events));
	NET_BUS_CREATE("Events permission",ipcbus_kchannel_set_perm(
		net_bus_events,0,0,0444,NULL,0));
	NET_BUS_CREATE("Snapshot",ipcbus_kmethod_create_group(NET_BUS_PATH,"Snapshot",0,0,IPCBUS_SYSTEM_ONLY|0555,
		net_bus_snapshot_call,NULL,&net_bus_snapshot_method));
	NET_BUS_CREATE("Sockets",ipcbus_kmethod_create_service(NET_BUS_PATH,"Sockets","netd",
		net_bus_sockets,NULL,&net_bus_sockets_method));
	NET_BUS_CREATE("AcquireOwner",ipcbus_kmethod_create_group(NET_BUS_PATH,"AcquireOwner",0,
		IPCBUS_GROUP_NETADMIN,IPCBUS_SYSTEM_ONLY|0750,net_bus_acquire_call,NULL,&net_bus_acquire_method));
	NET_BUS_CREATE("ReleaseOwner",ipcbus_kmethod_create_group(NET_BUS_PATH,"ReleaseOwner",0,
		IPCBUS_GROUP_NETADMIN,IPCBUS_SYSTEM_ONLY|0750,net_bus_release_call,NULL,&net_bus_release_method));
	NET_BUS_CREATE("RouteGet",ipcbus_kmethod_create_group(NET_BUS_PATH,"RouteGet",0,0,IPCBUS_SYSTEM_ONLY|0555,
		net_bus_route_get,NULL,&net_bus_route_method));
	NET_BUS_CREATE("SetMasquerade",ipcbus_kmethod_create_group(NET_BUS_PATH,
		"SetMasquerade",0,0,0600,net_bus_set_masquerade,NULL,&net_bus_masquerade_method));
	NET_BUS_CREATE("links",net_bus_links_init());
	net_bus_prepared=true;
	net_bus_ready=true;
	mutex_unlock(&net_bus_prepare_lock);
#undef NET_BUS_CREATE
	return 0;
fail:
	while(net_bus_links)net_bus_link_objects_remove(net_bus_links);
	ipcbus_kmethod_destroy(net_bus_route_method);
	ipcbus_kmethod_destroy(net_bus_masquerade_method);
	ipcbus_kmethod_destroy(net_bus_release_method);
	ipcbus_kmethod_destroy(net_bus_acquire_method);
	ipcbus_kmethod_destroy(net_bus_sockets_method);
	ipcbus_kmethod_destroy(net_bus_snapshot_method);
	ipcbus_kchannel_destroy(net_bus_events);
	ipcbus_kproperty_destroy(net_bus_state_prop);
	ipcbus_kproperty_destroy(net_bus_links_prop);
	ipcbus_kproperty_destroy(net_bus_generation_prop);
	ipcbus_kproperty_destroy(net_bus_version_prop);
	net_bus_route_method=NULL;
	net_bus_masquerade_method=NULL;
	net_bus_release_method=NULL;
	net_bus_acquire_method=NULL;
	net_bus_sockets_method=NULL;
	net_bus_snapshot_method=NULL;
	net_bus_events=NULL;
	net_bus_state_prop=NULL;
	net_bus_links_prop=NULL;
	net_bus_generation_prop=NULL;
	net_bus_version_prop=NULL;
	mutex_unlock(&net_bus_prepare_lock);
#undef NET_BUS_CREATE
	return r;
}
REGISTER_IPCBUS_NAMESPACE(network,NET_BUS_PATH,net_bus_init);
