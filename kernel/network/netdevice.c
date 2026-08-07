/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Protocol-independent network interface registry and packet handoff.
 */

#define TAG "netdev"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/kernel.h>
#include<kernel/netdevice.h>

static spinlock netdev_lock=spinlock_initiator;
static net_device*netdev_list;
static net_packet_handler*packet_handlers;
static uint32_t next_ifindex=1;
static size_t packet_handler_count;

static net_device*find_name_locked(const char*name){
	net_device*dev;
	for(dev=netdev_list;dev;dev=dev->next)
		if(!strcmp(dev->name,name))return dev;
	return NULL;
}

static net_device*find_index_locked(uint32_t ifindex){
	net_device*dev;
	for(dev=netdev_list;dev;dev=dev->next)
		if(dev->ifindex==ifindex)return dev;
	return NULL;
}

static uint32_t allocate_ifindex_locked(void){
	uint32_t first=next_ifindex,index;
	if(!first)first=1;
	index=first;
	do{
		if(!find_index_locked(index)){
			next_ifindex=index+1;
			if(!next_ifindex)next_ifindex=1;
			return index;
		}
		index++;
		if(!index)index=1;
	}while(index!=first);
	return 0;
}

static bool name_pattern_valid(const char*name){
	const char*p;
	if(!name||!name[0])return false;
	if(!(p=strstr(name,"%d")))return strchr(name,'%')==NULL;
	return strchr(p+2,'%')==NULL&&p==strchr(name,'%');
}

static int assign_name_locked(net_device*dev){
	char candidate[NETDEV_NAME_LEN];
	unsigned number;
	if(!strstr(dev->name,"%d"))
		return find_name_locked(dev->name)?EEXIST:0;
	for(number=0;number<UINT16_MAX;number++){
		int used=snprintf(candidate,sizeof(candidate),dev->name,(int)number);
		if(used<0||(size_t)used>=sizeof(candidate))return ENAMETOOLONG;
		if(!find_name_locked(candidate)){
			strlcpy(dev->name,candidate,sizeof(dev->name));
			return 0;
		}
	}
	return ENFILE;
}

net_device*netdev_alloc(
	size_t private_size,const char*name,const net_device_ops*ops
){
	net_device*dev;
	size_t bytes;
	if(unlikely(!name_pattern_valid(name)||!ops||!ops->start_xmit))
		EPRET(EINVAL);
	if(unlikely(strlen(name)>=NETDEV_NAME_LEN))EPRET(ENAMETOOLONG);
	if(unlikely(private_size>SIZE_MAX-sizeof(*dev)))EPRET(EOVERFLOW);
	bytes=sizeof(*dev)+private_size;
	if(unlikely(!(dev=zalloc(bytes))))return NULL;
	spinlock_init(&dev->lock);
	spinlock_init(&dev->tx_lock);
	strlcpy(dev->name,name,sizeof(dev->name));
	dev->ops=ops;
	dev->mtu=NETDEV_DEFAULT_MTU;
	dev->tx_queue_len=1000;
	dev->private_size=private_size;
	dev->private=private_size?(void*)(dev+1):NULL;
	dev->refcnt=1;
	return dev;
}

net_device*netdev_get(net_device*dev){
	if(unlikely(!dev))return NULL;
	spinlock_lock(&netdev_lock);
	if(unlikely(!dev->refcnt))dev=NULL;
	else dev->refcnt++;
	spinlock_unlock(&netdev_lock);
	return dev;
}

void netdev_put(net_device*dev){
	bool release=false;
	if(unlikely(!dev))return;
	spinlock_lock(&netdev_lock);
	if(WARN_ON(!dev->refcnt)){
		spinlock_unlock(&netdev_lock);
		return;
	}
	if(--dev->refcnt==0){
		if(WARN_ON(dev->registered))dev->refcnt++;
		else release=true;
	}
	spinlock_unlock(&netdev_lock);
	if(release)free(dev);
}

void*netdev_priv(net_device*dev){
	return dev?dev->private:NULL;
}

int netdev_register(net_device*dev){
	int r;
	uint32_t index;
	if(unlikely(!dev||!dev->ops||!dev->ops->start_xmit||
		!name_pattern_valid(dev->name)))RET(EINVAL);
	spinlock_lock(&netdev_lock);
	if(dev->registered){r=EEXIST;goto done;}
	if((r=assign_name_locked(dev))!=0)goto done;
	if(!(index=allocate_ifindex_locked())){r=ENFILE;goto done;}
	dev->ifindex=index;
	dev->next=netdev_list;
	netdev_list=dev;
	spinlock_lock(&dev->lock);
	dev->rx_user_flags=dev->flags&(
		NETDEV_F_PROMISC|NETDEV_F_ALLMULTI|NETDEV_F_NOARP
	);
	dev->registered=true;
	spinlock_unlock(&dev->lock);
	dev->refcnt++; /* registry reference */
	r=0;
	done:
	spinlock_unlock(&netdev_lock);
	return r?SETERR(r):0;
}

int netdev_unregister(net_device*dev){
	net_device**at;
	bool stop;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&dev->tx_lock);
	spinlock_lock(&netdev_lock);
	for(at=&netdev_list;*at&&*at!=dev;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&netdev_lock);
		spinlock_unlock(&dev->tx_lock);
		RET(ENOENT);
	}
	*at=dev->next;
	dev->next=NULL;
	spinlock_lock(&dev->lock);
	dev->registered=false;
	spinlock_unlock(&dev->lock);
	spinlock_unlock(&netdev_lock);

	spinlock_lock(&dev->lock);
	stop=has_bit(dev->flags,NETDEV_F_UP);
	dev->flags&=~(NETDEV_F_UP|NETDEV_F_RUNNING);
	spinlock_unlock(&dev->lock);
	if(stop&&dev->ops->stop)r=dev->ops->stop(dev);
	spinlock_unlock(&dev->tx_lock);
	netdev_put(dev);
	return r?SETERR(r):0;
}

net_device*netdev_get_by_name(const char*name){
	net_device*dev;
	if(unlikely(!name||!name[0]))EPRET(EINVAL);
	spinlock_lock(&netdev_lock);
	dev=find_name_locked(name);
	if(dev)dev->refcnt++;
	spinlock_unlock(&netdev_lock);
	if(!dev)SETERR(ENODEV);
	return dev;
}

net_device*netdev_get_by_index(uint32_t ifindex){
	net_device*dev;
	if(unlikely(!ifindex))EPRET(EINVAL);
	spinlock_lock(&netdev_lock);
	dev=find_index_locked(ifindex);
	if(dev)dev->refcnt++;
	spinlock_unlock(&netdev_lock);
	if(!dev)SETERR(ENODEV);
	return dev;
}

static void fill_info_locked(net_device*dev,net_device_info*info){
	memzero(info,sizeof(*info));
	strlcpy(info->name,dev->name,sizeof(info->name));
	info->ifindex=dev->ifindex;
	info->flags=dev->flags;
	info->mtu=dev->mtu;
	info->tx_queue_len=dev->tx_queue_len;
	info->type=dev->type;
	info->addr_len=dev->addr_len;
	memcpy(info->dev_addr,dev->dev_addr,sizeof(info->dev_addr));
	info->stats=dev->stats;
}

int netdev_get_info(net_device*dev,net_device_info*info){
	if(unlikely(!dev||!info))RET(EINVAL);
	spinlock_lock(&dev->lock);
	fill_info_locked(dev,info);
	spinlock_unlock(&dev->lock);
	return 0;
}

int netdev_snapshot(
	net_device_info*out,size_t capacity,size_t*written,size_t*total
){
	net_device*dev;
	size_t count=0,used=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	spinlock_lock(&netdev_lock);
	for(dev=netdev_list;dev;dev=dev->next){
		if(used<capacity){
			spinlock_lock(&dev->lock);
			fill_info_locked(dev,&out[used]);
			spinlock_unlock(&dev->lock);
			used++;
		}
		count++;
	}
	spinlock_unlock(&netdev_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

int netdev_set_up(net_device*dev,bool up){
	bool current;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&dev->tx_lock);
	spinlock_lock(&dev->lock);
	if(!dev->registered){spinlock_unlock(&dev->lock);r=ENODEV;goto done;}
	current=has_bit(dev->flags,NETDEV_F_UP);
	spinlock_unlock(&dev->lock);
	if(current==up)goto done;
	if(up){
		if(dev->ops->open&&(r=dev->ops->open(dev))!=0)goto done;
		spinlock_lock(&dev->lock);
		dev->flags|=NETDEV_F_UP;
		spinlock_unlock(&dev->lock);
	}else{
		if(dev->ops->stop&&(r=dev->ops->stop(dev))!=0)goto done;
		spinlock_lock(&dev->lock);
		dev->flags&=~(NETDEV_F_UP|NETDEV_F_RUNNING);
		spinlock_unlock(&dev->lock);
	}
	done:
	spinlock_unlock(&dev->tx_lock);
	return r?SETERR(r):0;
}

int netdev_set_carrier(net_device*dev,bool carrier){
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&dev->lock);
	if(!dev->registered){spinlock_unlock(&dev->lock);RET(ENODEV);}
	if(carrier)dev->flags|=NETDEV_F_RUNNING;
	else dev->flags&=~NETDEV_F_RUNNING;
	spinlock_unlock(&dev->lock);
	return 0;
}

int netdev_set_mtu(net_device*dev,uint32_t mtu){
	int r=0;
	if(unlikely(!dev||mtu==0))RET(EINVAL);
	spinlock_lock(&dev->tx_lock);
	spinlock_lock(&dev->lock);
	if(!dev->registered){spinlock_unlock(&dev->lock);r=ENODEV;goto done;}
	spinlock_unlock(&dev->lock);
	if(dev->ops->set_mtu&&(r=dev->ops->set_mtu(dev,mtu))!=0)goto done;
	spinlock_lock(&dev->lock);
	dev->mtu=mtu;
	spinlock_unlock(&dev->lock);
	done:
	spinlock_unlock(&dev->tx_lock);
	return r?SETERR(r):0;
}

int netdev_set_name(net_device*dev,const char*name){
	int r=0;
	if(unlikely(!dev||!name||!name[0]))RET(EINVAL);
	if(unlikely(strlen(name)>=NETDEV_NAME_LEN||strchr(name,'%')))RET(EINVAL);
	spinlock_lock(&netdev_lock);
	if(!dev->registered)r=ENODEV;
	else if(find_name_locked(name)&&strcmp(dev->name,name))r=EEXIST;
	else{
		spinlock_lock(&dev->lock);
		strlcpy(dev->name,name,sizeof(dev->name));
		spinlock_unlock(&dev->lock);
	}
	spinlock_unlock(&netdev_lock);
	return r?SETERR(r):0;
}

int netdev_set_tx_queue_len(net_device*dev,uint32_t length){
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&dev->lock);
	if(!dev->registered){spinlock_unlock(&dev->lock);RET(ENODEV);}
	dev->tx_queue_len=length;
	spinlock_unlock(&dev->lock);
	return 0;
}

int netdev_set_flags(net_device*dev,uint32_t flags,uint32_t mask){
	uint32_t changeable=NETDEV_F_PROMISC|NETDEV_F_ALLMULTI|NETDEV_F_NOARP;
	uint32_t old,next,user;
	int r=0;
	if(unlikely(!dev||has_bit(mask,NETDEV_F_UP)))RET(EINVAL);
	if(unlikely(mask&~changeable))RET(EINVAL);
	spinlock_lock(&dev->tx_lock);
	spinlock_lock(&dev->lock);
	if(!dev->registered){spinlock_unlock(&dev->lock);r=ENODEV;goto done;}
	old=dev->flags;
	user=(dev->rx_user_flags&~mask)|(flags&mask);
	next=(old&~changeable)|(user&changeable);
	if(dev->promiscuity)next|=NETDEV_F_PROMISC;
	if(dev->allmulti)next|=NETDEV_F_ALLMULTI;
	spinlock_unlock(&dev->lock);
	if(next==old){
		spinlock_lock(&dev->lock);
		dev->rx_user_flags=user;
		spinlock_unlock(&dev->lock);
		goto done;
	}
	if(dev->ops->set_rx_mode&&(r=dev->ops->set_rx_mode(dev,next))!=0)goto done;
	spinlock_lock(&dev->lock);
	dev->rx_user_flags=user;
	dev->flags=next;
	spinlock_unlock(&dev->lock);
	done:
	spinlock_unlock(&dev->tx_lock);
	return r?SETERR(r):0;
}

int netdev_change_rx_mode(net_device*dev,uint32_t flag,int delta){
	unsigned current,next_count;
	uint32_t old,next;
	int r=0;
	if(unlikely(!dev||(flag!=NETDEV_F_PROMISC&&flag!=NETDEV_F_ALLMULTI)||
		(delta!=1&&delta!=-1)))RET(EINVAL);
	spinlock_lock(&dev->tx_lock);
	spinlock_lock(&dev->lock);
	if(!dev->registered){spinlock_unlock(&dev->lock);r=ENODEV;goto done;}
	current=flag==NETDEV_F_PROMISC?dev->promiscuity:dev->allmulti;
	if(delta<0&&!current){spinlock_unlock(&dev->lock);r=ENOENT;goto done;}
	if(delta>0&&current==UINT_MAX){spinlock_unlock(&dev->lock);r=EOVERFLOW;goto done;}
	next_count=delta>0?current+1:current-1;
	old=next=dev->flags;
	if(next_count)next|=flag;
	else if(!has_bit(dev->rx_user_flags,flag))next&=~flag;
	spinlock_unlock(&dev->lock);
	if(next!=old&&dev->ops->set_rx_mode&&
	   (r=dev->ops->set_rx_mode(dev,next))!=0)goto done;
	spinlock_lock(&dev->lock);
	if(flag==NETDEV_F_PROMISC)dev->promiscuity=next_count;
	else dev->allmulti=next_count;
	dev->flags=next;
	spinlock_unlock(&dev->lock);
	done:
	spinlock_unlock(&dev->tx_lock);
	return r?SETERR(r):0;
}

int netdev_set_address(net_device*dev,const void*address,size_t length){
	int r=0;
	bool registered;
	if(unlikely(!dev||(!address&&length)||length>NETDEV_ADDR_LEN))RET(EINVAL);
	spinlock_lock(&dev->tx_lock);
	spinlock_lock(&dev->lock);
	registered=dev->registered;
	spinlock_unlock(&dev->lock);
	if(registered&&dev->ops->set_mac_address&&
	   (r=dev->ops->set_mac_address(dev,address,length))!=0)goto done;
	spinlock_lock(&dev->lock);
	memzero(dev->dev_addr,sizeof(dev->dev_addr));
	if(length)memcpy(dev->dev_addr,address,length);
	dev->addr_len=(uint8_t)length;
	spinlock_unlock(&dev->lock);
	done:
	spinlock_unlock(&dev->tx_lock);
	return r?SETERR(r):0;
}

int netdev_xmit(net_device*dev,const void*packet,size_t length){
	int r;
	if(unlikely(!dev||(!packet&&length)||!length))RET(EINVAL);
	spinlock_lock(&dev->tx_lock);
	spinlock_lock(&dev->lock);
	if(!dev->registered){spinlock_unlock(&dev->lock);r=ENODEV;goto done;}
	if(!has_bit(dev->flags,NETDEV_F_UP)){
		dev->stats.tx_dropped++;
		spinlock_unlock(&dev->lock);
		r=ENETDOWN;
		goto done;
	}
	spinlock_unlock(&dev->lock);
	r=dev->ops->start_xmit(dev,packet,length);
	spinlock_lock(&dev->lock);
	if(r)dev->stats.tx_errors++;
	else dev->stats.tx_packets++,dev->stats.tx_bytes+=length;
	spinlock_unlock(&dev->lock);
	done:
	spinlock_unlock(&dev->tx_lock);
	return r?SETERR(r):0;
}

int net_packet_handler_register(net_packet_handler*handler){
	net_packet_handler*it;
	if(unlikely(!handler||!handler->receive))RET(EINVAL);
	spinlock_lock(&netdev_lock);
	for(it=packet_handlers;it;it=it->next)if(it==handler)break;
	if(it||handler->registered){spinlock_unlock(&netdev_lock);RET(EEXIST);}
	if(packet_handler_count>=NETDEV_RX_HANDLERS_MAX){
		spinlock_unlock(&netdev_lock);
		RET(ENOSPC);
	}
	handler->active=0;
	handler->next=packet_handlers;
	packet_handlers=handler;
	handler->registered=true;
	packet_handler_count++;
	spinlock_unlock(&netdev_lock);
	return 0;
}

int net_packet_handler_unregister(net_packet_handler*handler){
	net_packet_handler**at;
	if(unlikely(!handler))RET(EINVAL);
	spinlock_lock(&netdev_lock);
	for(at=&packet_handlers;*at&&*at!=handler;at=&(*at)->next);
	if(!*at){spinlock_unlock(&netdev_lock);RET(ENOENT);}
	/* The caller can retry once a receive callback has returned. */
	if(handler->active){spinlock_unlock(&netdev_lock);RET(EBUSY);}
	*at=handler->next;
	handler->next=NULL;
	handler->registered=false;
	packet_handler_count--;
	spinlock_unlock(&netdev_lock);
	return 0;
}

static int netdev_dispatch_packet(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info,bool outgoing
){
	net_packet_handler*selected[NETDEV_RX_HANDLERS_MAX];
	net_packet_handler*handler;
	size_t count=0,i;
	int r=ENOPROTOOPT,one;
	if(unlikely(!dev||(!packet&&length)||!length))RET(EINVAL);
	spinlock_lock(&dev->lock);
	if(!dev->registered){spinlock_unlock(&dev->lock);RET(ENODEV);}
	if(!has_bit(dev->flags,NETDEV_F_UP)){
		if(!outgoing)dev->stats.rx_dropped++;
		spinlock_unlock(&dev->lock);
		RET(ENETDOWN);
	}
	spinlock_unlock(&dev->lock);
	spinlock_lock(&netdev_lock);
	for(handler=packet_handlers;handler;handler=handler->next){
		if(outgoing&&!handler->receive_outgoing)continue;
		if(handler->protocol!=NET_PROTOCOL_ALL&&handler->protocol!=protocol)
			continue;
		handler->active++;
		selected[count++]=handler;
	}
	spinlock_unlock(&netdev_lock);
	for(i=0;i<count;i++){
		handler=selected[i];
		one=handler->receive(dev,protocol,packet,length,info,handler->private);
		if(!one)r=0;
		else if(r==ENOPROTOOPT)r=one;
		spinlock_lock(&netdev_lock);
		WARN_ON(!handler->active);
		if(handler->active)handler->active--;
		spinlock_unlock(&netdev_lock);
	}
	if(!outgoing){
		spinlock_lock(&dev->lock);
		if(!r)dev->stats.rx_packets++,dev->stats.rx_bytes+=length;
		else if(r==ENOPROTOOPT)dev->stats.rx_dropped++;
		else dev->stats.rx_errors++;
		spinlock_unlock(&dev->lock);
	}
	return r?SETERR(r):0;
}

int netdev_receive_info(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info
){
	return netdev_dispatch_packet(dev,protocol,packet,length,info,false);
}

int netdev_receive(
	net_device*dev,uint16_t protocol,const void*packet,size_t length
){
	return netdev_receive_info(dev,protocol,packet,length,NULL);
}

int netdev_packet_outgoing(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info
){
	net_packet_info outgoing={0};
	if(info)outgoing=*info;
	outgoing.outgoing=true;
	(void)netdev_dispatch_packet(dev,protocol,packet,length,&outgoing,true);
	return 0;
}
