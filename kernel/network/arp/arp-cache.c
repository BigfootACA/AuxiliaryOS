/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv4 ARP neighbour cache.
 */

#define TAG "arp-cache"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include "arp.h"

typedef struct arp_entry arp_entry;

struct arp_entry{
	arp_entry*next;
	net_device*dev;
	uint32_t address;
	uint8_t hardware[ETH_ALEN];
	uint16_t hardware_type;
	uint16_t flags;
};

static spinlock arp_cache_lock=spinlock_initiator;
static arp_entry*arp_entries;
static size_t arp_entry_count;

static arp_entry*arp_find_locked(net_device*dev,uint32_t address){
	arp_entry*entry;
	for(entry=arp_entries;entry;entry=entry->next)
		if(entry->dev==dev&&entry->address==address)return entry;
	return NULL;
}

int arp_cache_lookup(net_device*dev,uint32_t address,uint8_t hardware[ETH_ALEN],uint16_t*flags){
	arp_entry*entry;
	if(!dev||!address||!hardware)return EINVAL;
	spinlock_lock(&arp_cache_lock);
	entry=arp_find_locked(dev,address);
	if(!entry||!has_bit(entry->flags,ATF_COM)){
		spinlock_unlock(&arp_cache_lock);
		return ENOENT;
	}
	memcpy(hardware,entry->hardware,ETH_ALEN);
	if(flags)*flags=entry->flags;
	spinlock_unlock(&arp_cache_lock);
	return 0;
}

static void arp_entry_free(arp_entry*entry){
	if(!entry)return;
	netdev_put(entry->dev);
	free(entry);
}

static bool arp_hardware_valid(const uint8_t hardware[ETH_ALEN]){
	return hardware&&ethernet_address_valid(hardware);
}

bool arp_cache_learn(net_device*dev,uint32_t address,const uint8_t hardware[ETH_ALEN]){
	arp_entry*entry,*allocated=NULL,*evicted=NULL;
	bool installed=false;
	if(!dev||!address||!arp_hardware_valid(hardware))return false;
	spinlock_lock(&arp_cache_lock);
	entry=arp_find_locked(dev,address);
	if(entry){
		if(!has_bit(entry->flags,ATF_PERM)){
			memcpy(entry->hardware,hardware,ETH_ALEN);
			entry->flags|=ATF_COM;
		}
		installed=has_bit(entry->flags,ATF_COM);
		spinlock_unlock(&arp_cache_lock);
		return installed;
	}
	spinlock_unlock(&arp_cache_lock);
	allocated=zalloc(sizeof(*allocated));
	if(!allocated)return false;
	allocated->dev=netdev_get(dev);
	if(!allocated->dev){
		free(allocated);
		return false;
	}
	allocated->address=address;
	memcpy(allocated->hardware,hardware,ETH_ALEN);
	allocated->hardware_type=ARPHRD_ETHER;
	allocated->flags=ATF_COM;
	spinlock_lock(&arp_cache_lock);
	entry=arp_find_locked(dev,address);
	if(entry){
		if(!has_bit(entry->flags,ATF_PERM)){
			memcpy(entry->hardware,hardware,ETH_ALEN);
			entry->flags|=ATF_COM;
		}
		installed=has_bit(entry->flags,ATF_COM);
		spinlock_unlock(&arp_cache_lock);
		arp_entry_free(allocated);
		return installed;
	}
	if(arp_entry_count>=IPV4_ARP_MAX){
		arp_entry**at;
		for(at=&arp_entries;*at;at=&(*at)->next)
			if(!has_bit((*at)->flags,ATF_PERM))break;
		if(*at){
			evicted=*at;
			*at=evicted->next;
			arp_entry_count--;
		}
	}
	if(arp_entry_count<IPV4_ARP_MAX){
		allocated->next=arp_entries;
		arp_entries=allocated;
		arp_entry_count++;
		installed=true;
		allocated=NULL;
	}
	spinlock_unlock(&arp_cache_lock);
	arp_entry_free(evicted);
	arp_entry_free(allocated);
	return installed;
}

static void arp_info_fill(const arp_entry*entry,ipv4_arp_info*info){
	net_device_info device;
	memzero(info,sizeof(*info));
	if(netdev_get_info(entry->dev,&device)==0){
		strlcpy(info->name,device.name,sizeof(info->name));
		info->ifindex=device.ifindex;
	}
	info->address=entry->address;
	memcpy(info->hardware,entry->hardware,ETH_ALEN);
	info->hardware_type=entry->hardware_type;
	info->flags=entry->flags;
}

int ipv4_arp_set(net_device*dev,uint32_t address,const uint8_t hardware[ETH_ALEN],uint16_t flags){
	arp_entry*entry,*allocated;
	net_device_info info;
	if(unlikely(!dev||!address||!hardware))RET(EINVAL);
	CHKRET(netdev_get_info(dev,&info));
	if(unlikely(info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN))RET(EAFNOSUPPORT);
	if(unlikely(!arp_hardware_valid(hardware)))RET(EINVAL);
	allocated=zalloc(sizeof(*allocated));
	if(unlikely(!allocated))RET(ENOMEM);
	allocated->dev=netdev_get(dev);
	if(!allocated->dev){
		free(allocated);
		RET(ENODEV);
	}
	allocated->address=address;
	memcpy(allocated->hardware,hardware,ETH_ALEN);
	allocated->hardware_type=ARPHRD_ETHER;
	allocated->flags=flags|ATF_COM;
	spinlock_lock(&arp_cache_lock);
	entry=arp_find_locked(dev,address);
	if(entry){
		memcpy(entry->hardware,hardware,ETH_ALEN);
		entry->hardware_type=ARPHRD_ETHER;
		entry->flags=flags|ATF_COM;
		spinlock_unlock(&arp_cache_lock);
		arp_pending_flush(dev,address);
		arp_entry_free(allocated);
		return 0;
	}
	if(arp_entry_count>=IPV4_ARP_MAX){
		spinlock_unlock(&arp_cache_lock);
		arp_entry_free(allocated);
		RET(ENOSPC);
	}
	allocated->next=arp_entries;
	arp_entries=allocated;
	arp_entry_count++;
	spinlock_unlock(&arp_cache_lock);
	arp_pending_flush(dev,address);
	return 0;
}

int ipv4_arp_delete(net_device*dev,uint32_t address){
	arp_entry**at,*entry;
	if(unlikely(!dev||!address))RET(EINVAL);
	spinlock_lock(&arp_cache_lock);
	for(at=&arp_entries;*at;at=&(*at)->next)
		if((*at)->dev==dev&&(*at)->address==address)break;
	if(!*at){
		spinlock_unlock(&arp_cache_lock);
		RET(ENXIO);
	}
	entry=*at;
	*at=entry->next;
	arp_entry_count--;
	spinlock_unlock(&arp_cache_lock);
	arp_entry_free(entry);
	return 0;
}

int ipv4_arp_lookup(net_device*dev,uint32_t address,uint8_t hardware[ETH_ALEN],uint16_t*flags){
	if(unlikely(!dev||!address||!hardware))RET(EINVAL);
	if(arp_cache_lookup(dev,address,hardware,flags)!=0)RET(ENXIO);
	return 0;
}

int ipv4_arp_snapshot(ipv4_arp_info*out,size_t capacity,size_t*written,size_t*total){
	arp_entry*entry;
	size_t used=0,count=0;
	if(unlikely(capacity&&!out))RET(EINVAL);
	spinlock_lock(&arp_cache_lock);
	for(entry=arp_entries;entry;entry=entry->next){
		if(used<capacity)arp_info_fill(entry,&out[used++]);
		count++;
	}
	spinlock_unlock(&arp_cache_lock);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

void ipv4_arp_flush_device(net_device*dev){
	arp_entry**at,*entry,*removed=NULL;
	if(!dev)return;
	spinlock_lock(&arp_cache_lock);
	for(at=&arp_entries;*at;){
		if((*at)->dev!=dev){
			at=&(*at)->next;
			continue;
		}
		entry=*at;
		*at=entry->next;
		entry->next=removed;
		removed=entry;
		arp_entry_count--;
	}
	spinlock_unlock(&arp_cache_lock);
	while(removed){
		entry=removed;
		removed=entry->next;
		arp_entry_free(entry);
	}
	arp_pending_discard_device(dev);
}
