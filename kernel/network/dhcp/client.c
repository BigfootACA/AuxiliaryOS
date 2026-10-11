/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * DHCPv4 client state and device lease management.
 */

#define TAG "dhcp-client"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<linux/if_ether.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/time/timer.h>
#include "dhcp.h"

#define DHCP_RETRY_MS 1000U
#define DHCP_MAX_ATTEMPTS 3U
#define DHCP_SCAN_MS 1000U
#define DHCP_CLIENT_MAX 32U

typedef enum dhcp_state{
	DHCP_STATE_INIT,
	DHCP_STATE_SELECTING,
	DHCP_STATE_REQUESTING,
	DHCP_STATE_CONFIGURING,
	DHCP_STATE_BOUND,
	DHCP_STATE_RENEWING,
	DHCP_STATE_REBINDING,
	DHCP_STATE_RECONFIGURING,
}dhcp_state;

typedef struct dhcp_client dhcp_client;
struct dhcp_client{
	dhcp_client*next;
	net_device*dev;
	uint32_t xid;
	uint8_t hardware[ETH_ALEN];
	uint32_t offered_address;
	uint32_t netmask;
	uint32_t router;
	uint32_t server;
	uint32_t dns[DHCP_DNS_MAX];
	size_t dns_count;
	uint32_t lease_seconds;
	uint32_t renew_seconds;
	uint32_t rebind_seconds;
	uint64_t deadline;
	uint64_t lease_deadline;
	uint64_t renew_deadline;
	uint64_t rebind_deadline;
	uint64_t lease_id;
	unsigned attempts;
	dhcp_state state;
	bool event;
	bool expire_pending;
	bool address_owned;
	bool default_route_owned;
	dhcp_lease pending_lease;
};

static spinlock dhcp_lock=spinlock_initiator;
static wait_queue dhcp_wait=wait_queue_initiator("dhcp");
static dhcp_client*dhcp_clients;
static size_t dhcp_client_count;
static task*dhcp_worker_task;
static net_device*dhcp_active_device;
static uint64_t dhcp_next_lease_id;
static uint32_t dhcp_xid_state=0x6d2b79f5U;

static void dhcp_normalize_times_locked(dhcp_client*client){
	uint32_t lease,renew,rebind;
	if(!client)return;
	lease=client->lease_seconds?:3600U;
	client->lease_seconds=lease;
	if(lease<=2U){
		client->renew_seconds=lease;
		client->rebind_seconds=lease;
		return;
	}
	renew=client->renew_seconds;
	if(!renew||renew>=lease)renew=MAX(1U,lease/2U);
	rebind=client->rebind_seconds;
	if(!rebind||rebind>=lease)rebind=MAX(renew+1U,(lease*7U)/8U);
	if(rebind>=lease)rebind=lease-1U;
	if(rebind<=renew)renew=rebind>1U?rebind-1U:1U;
	client->renew_seconds=renew;
	client->rebind_seconds=rebind;
}

static void dhcp_set_deadlines_locked(dhcp_client*client,uint64_t now){
	if(!client)return;
	dhcp_normalize_times_locked(client);
	client->lease_deadline=now+(uint64_t)client->lease_seconds*1000ULL;
	client->renew_deadline=now+(uint64_t)client->renew_seconds*1000ULL;
	client->rebind_deadline=now+(uint64_t)client->rebind_seconds*1000ULL;
	client->deadline=client->lease_deadline;
}

static uint64_t dhcp_retry_deadline(uint64_t now,uint64_t end){
	uint64_t remaining,delay;
	if(end<=now)return now;
	remaining=end-now;
	delay=MAX(remaining/2,(uint64_t)DHCP_RETRY_MS);
	if(delay>remaining)delay=remaining;
	return now+delay;
}

static dhcp_client*dhcp_find_locked(net_device*dev){
	dhcp_client*client;
	for(client=dhcp_clients;client;client=client->next)
		if(client->dev==dev)return client;
	return NULL;
}

static void dhcp_client_free(dhcp_client*client){
	if(!client)return;
	netdev_put(client->dev);
	free(client);
}

static uint32_t dhcp_new_xid(net_device*dev,const uint8_t hardware[ETH_ALEN]){
	uint64_t tick=timer_read_tick();
	uint32_t value=dhcp_xid_state^(uint32_t)tick^(uint32_t)(tick>>32)^(uint32_t)(uintptr_t)dev^(uint32_t)++dhcp_next_lease_id;
	for(size_t i=0;i<ETH_ALEN;i++)value=value*33U+hardware[i];
	value^=value<<13;
	value^=value>>17;
	value^=value<<5;
	dhcp_xid_state=value?:0x13572468U;
	return dhcp_xid_state;
}

bool dhcp_client_receive(net_device*dev,const dhcp_lease*lease){
	dhcp_client*client;
	bool handled=false;
	if(!dev||!lease)return false;
	spinlock_lock(&dhcp_lock);
	client=dhcp_find_locked(dev);
	if(!client||client->xid!=lease->xid||memcmp(client->hardware,lease->hardware,ETH_ALEN))goto done;
	if(lease->message_type==DHCP_OFFER&&client->state==DHCP_STATE_SELECTING&&lease->offered_address&&lease->server){
		client->offered_address=lease->offered_address;
		client->server=lease->server;
		client->netmask=lease->netmask;
		client->router=lease->router;
		memzero(client->dns,sizeof(client->dns));
		memcpy(client->dns,lease->dns,lease->dns_count*sizeof(lease->dns[0]));
		client->dns_count=lease->dns_count;
		client->lease_seconds=lease->lease_seconds;
		client->renew_seconds=lease->renew_seconds;
		client->rebind_seconds=lease->rebind_seconds;
		client->event=true;
		handled=true;
	}else if(
		lease->message_type==DHCP_ACK&&
		(client->state==DHCP_STATE_REQUESTING||client->state==DHCP_STATE_RENEWING||client->state==DHCP_STATE_REBINDING)&&
		(client->state==DHCP_STATE_REBINDING||!lease->server||lease->server==client->server)&&
		(
			client->state!=DHCP_STATE_REQUESTING||!lease->offered_address||
			lease->offered_address==client->offered_address
		)
	){
		bool renewing=client->state==DHCP_STATE_RENEWING||client->state==DHCP_STATE_REBINDING;
		if(renewing){
			client->pending_lease=*lease;
			client->pending_lease.offered_address=lease->offered_address?:client->offered_address;
			client->pending_lease.server=lease->server?:client->server;
			if(!lease->has_netmask)client->pending_lease.netmask=client->netmask;
			if(!lease->has_router)client->pending_lease.router=client->router;
			if(!lease->has_dns){
				memcpy(client->pending_lease.dns,client->dns,sizeof(client->dns));
				client->pending_lease.dns_count=client->dns_count;
			}
			if(!lease->has_lease)client->pending_lease.lease_seconds=client->lease_seconds;
			if(!lease->has_renew)client->pending_lease.renew_seconds=client->renew_seconds;
			if(!lease->has_rebind)client->pending_lease.rebind_seconds=client->rebind_seconds;
			client->state=DHCP_STATE_RECONFIGURING;
			client->event=true;
		}else{
			if(lease->offered_address)client->offered_address=lease->offered_address;
			if(lease->has_netmask)client->netmask=lease->netmask;
			if(lease->has_router)client->router=lease->router;
		}
		if(!renewing&&lease->has_dns){
			memzero(client->dns,sizeof(client->dns));
			memcpy(client->dns,lease->dns,lease->dns_count*sizeof(lease->dns[0]));
			client->dns_count=lease->dns_count;
		}
		if(!renewing){
			client->lease_seconds=lease->lease_seconds;
			client->renew_seconds=lease->renew_seconds;
			client->rebind_seconds=lease->rebind_seconds;
			client->event=true;
		}
		handled=true;
	}else if(lease->message_type==DHCP_NAK&&client->state==DHCP_STATE_REQUESTING&&lease->server==client->server){
		client->state=DHCP_STATE_INIT;
		client->event=false;
		client->expire_pending=true;
		client->offered_address=0;
		client->server=0;
		client->dns_count=0;
		memzero(client->dns,sizeof(client->dns));
		handled=true;
	}else if(
		lease->message_type==DHCP_NAK&&
		(client->state==DHCP_STATE_RENEWING||client->state==DHCP_STATE_REBINDING||client->state==DHCP_STATE_RECONFIGURING)&&
		(client->state==DHCP_STATE_REBINDING||!lease->server||lease->server==client->server)
	){
		client->state=DHCP_STATE_INIT;
		client->event=false;
		client->expire_pending=true;
		client->dns_count=0;
		memzero(client->dns,sizeof(client->dns));
		handled=true;
	}
	done:
	spinlock_unlock(&dhcp_lock);
	if(handled)wait_queue_wake_all(&dhcp_wait);
	return handled;
}

static bool dhcp_action_copy_locked(dhcp_client*client,dhcp_action_type type,dhcp_action*action){
	memzero(action,sizeof(*action));
	action->dev=netdev_get(client->dev);
	if(!action->dev)return false;
	dhcp_active_device=client->dev;
	action->type=type;
	action->xid=client->xid;
	memcpy(action->hardware,client->hardware,ETH_ALEN);
	action->offered_address=client->offered_address;
	action->netmask=client->netmask;
	action->router=client->router;
	action->server=client->server;
	action->lease_seconds=client->lease_seconds;
	action->renew_seconds=client->renew_seconds;
	action->rebind_seconds=client->rebind_seconds;
	memcpy(action->dns,client->dns,sizeof(action->dns));
	action->dns_count=client->dns_count;
	action->previous_address=client->offered_address;
	action->previous_netmask=client->netmask;
	action->previous_router=client->router;
	memcpy(action->previous_dns,client->dns,sizeof(action->previous_dns));
	action->previous_dns_count=client->dns_count;
	action->lease_id=client->lease_id;
	action->address_owned=client->address_owned;
	action->default_route_owned=client->default_route_owned;
	action->previous_address_owned=client->address_owned;
	action->previous_default_route_owned=client->default_route_owned;
	if(type==DHCP_ACTION_RECONFIGURE){
		action->offered_address=client->pending_lease.offered_address;
		action->netmask=client->pending_lease.netmask;
		action->router=client->pending_lease.router;
		action->server=client->pending_lease.server;
		action->lease_seconds=client->pending_lease.lease_seconds;
		action->renew_seconds=client->pending_lease.renew_seconds;
		action->rebind_seconds=client->pending_lease.rebind_seconds;
		memcpy(action->dns,client->pending_lease.dns,sizeof(action->dns));
		action->dns_count=client->pending_lease.dns_count;
	}
	return true;
}

static bool dhcp_next_action(uint64_t now,dhcp_action*action){
	dhcp_client*client;
	bool ready=false;
	spinlock_lock(&dhcp_lock);
	if(dhcp_active_device){
		spinlock_unlock(&dhcp_lock);
		return false;
	}
	for(client=dhcp_clients;client&&!ready;client=client->next){
		dhcp_action_type type=DHCP_ACTION_NONE;
		if(client->expire_pending){
			client->expire_pending=false;
			type=DHCP_ACTION_EXPIRE;
		}else if(client->state==DHCP_STATE_BOUND){
			if(client->lease_deadline&&now>=client->lease_deadline){
				client->state=DHCP_STATE_INIT;
				client->event=false;
				client->expire_pending=false;
				type=DHCP_ACTION_EXPIRE;
			}else if(client->renew_deadline&&now>=client->renew_deadline){
				client->attempts=1;
				client->deadline=dhcp_retry_deadline(now,client->rebind_deadline);
				client->state=DHCP_STATE_RENEWING;
				type=DHCP_ACTION_RENEW;
			}
		}else if(client->state==DHCP_STATE_INIT){
			client->xid=dhcp_new_xid(client->dev,client->hardware);
			client->attempts=1;
			client->deadline=now+DHCP_RETRY_MS;
			client->state=DHCP_STATE_SELECTING;
			type=DHCP_ACTION_DISCOVER;
		}else if(client->state==DHCP_STATE_SELECTING){
			if(client->event){
				client->event=false;
				client->attempts=1;
				client->deadline=now+DHCP_RETRY_MS;
				client->state=DHCP_STATE_REQUESTING;
				type=DHCP_ACTION_REQUEST;
			}else if(now>=client->deadline){
				if(client->attempts<DHCP_MAX_ATTEMPTS){
					client->attempts++;
					client->deadline=now+DHCP_RETRY_MS;
					type=DHCP_ACTION_DISCOVER;
				}else client->state=DHCP_STATE_INIT;
			}
		}else if(client->state==DHCP_STATE_REQUESTING){
			if(client->event){
				client->event=false;
				client->state=DHCP_STATE_CONFIGURING;
				type=DHCP_ACTION_CONFIGURE;
			}else if(now>=client->deadline){
				if(client->attempts<DHCP_MAX_ATTEMPTS){
					client->attempts++;
					client->deadline=now+DHCP_RETRY_MS;
					type=DHCP_ACTION_REQUEST;
				}else client->state=DHCP_STATE_INIT;
			}
		}else if(client->state==DHCP_STATE_RENEWING){
			if(now>=client->rebind_deadline){
				client->attempts=1;
				client->deadline=dhcp_retry_deadline(now,client->lease_deadline);
				client->state=DHCP_STATE_REBINDING;
				type=DHCP_ACTION_REBIND;
			}else if(now>=client->deadline){
				if(client->attempts<UINT_MAX)client->attempts++;
				client->deadline=dhcp_retry_deadline(now,client->rebind_deadline);
				type=DHCP_ACTION_RENEW;
			}
		}else if(client->state==DHCP_STATE_REBINDING){
			if(client->lease_deadline&&now>=client->lease_deadline){
				client->state=DHCP_STATE_INIT;
				client->expire_pending=false;
				type=DHCP_ACTION_EXPIRE;
			}else if(now>=client->deadline){
				if(client->attempts<UINT_MAX)client->attempts++;
				client->deadline=dhcp_retry_deadline(now,client->lease_deadline);
				type=DHCP_ACTION_REBIND;
			}
		}else if(client->state==DHCP_STATE_RECONFIGURING){
			if(client->event){
				client->event=false;
				type=DHCP_ACTION_RECONFIGURE;
			}
		}
		if(type!=DHCP_ACTION_NONE)ready=dhcp_action_copy_locked(client,type,action);
	}
	spinlock_unlock(&dhcp_lock);
	return ready;
}

static void dhcp_execute_action(dhcp_action*action){
	ipv4_address_info address;
	dhcp_client*client;
	int r=0;
	bool configured=false,rollback=false;
	if(action->type==DHCP_ACTION_DISCOVER)r=dhcp_send(action,DHCP_DISCOVER);
	else if(
		action->type==DHCP_ACTION_REQUEST||action->type==DHCP_ACTION_RENEW||
		action->type==DHCP_ACTION_REBIND
	)r=dhcp_send(action,DHCP_REQUEST);
	else if(action->type==DHCP_ACTION_CONFIGURE){
		r=dhcp_lease_configure(action,&address);
		spinlock_lock(&dhcp_lock);
		client=dhcp_find_locked(action->dev);
		if(client&&client->xid==action->xid&&client->lease_id==action->lease_id&&client->state==DHCP_STATE_CONFIGURING){
			client->state=r?DHCP_STATE_INIT:DHCP_STATE_BOUND;
			if(!r){
				client->address_owned=action->address_owned;
				client->default_route_owned=action->default_route_owned;
				client->renew_seconds=action->renew_seconds;
				client->rebind_seconds=action->rebind_seconds;
				dhcp_set_deadlines_locked(client,timer_read_milliseconds());
				configured=true;
			}
		}else if(!r)rollback=true;
		spinlock_unlock(&dhcp_lock);
		if(rollback)dhcp_lease_expire(action);
		if(configured)log_info(
			"%s: DHCP lease %u.%u.%u.%u/%u",address.name,
			(unsigned)(ntohl(address.address)>>24),(unsigned)((ntohl(address.address)>>16)&0xff),
			(unsigned)((ntohl(address.address)>>8)&0xff),(unsigned)(ntohl(address.address)&0xff),address.prefix_length
		);
	}else if(action->type==DHCP_ACTION_RECONFIGURE){
		r=dhcp_lease_reconfigure(action,&address);
		spinlock_lock(&dhcp_lock);
		client=dhcp_find_locked(action->dev);
		if(client&&client->xid==action->xid&&client->lease_id==action->lease_id&&client->state==DHCP_STATE_RECONFIGURING){
			client->event=false;
			memzero(&client->pending_lease,sizeof(client->pending_lease));
			if(!r){
				client->offered_address=action->offered_address;
				client->netmask=action->netmask;
				client->router=action->router;
				client->server=action->server;
				memcpy(client->dns,action->dns,sizeof(client->dns));
				client->dns_count=action->dns_count;
				client->lease_seconds=action->lease_seconds;
				client->renew_seconds=action->renew_seconds;
				client->rebind_seconds=action->rebind_seconds;
				client->address_owned=action->address_owned;
				client->default_route_owned=action->default_route_owned;
				client->state=DHCP_STATE_BOUND;
				dhcp_set_deadlines_locked(client,timer_read_milliseconds());
				configured=true;
			}else{
				client->state=DHCP_STATE_RENEWING;
				client->attempts=1;
				client->deadline=dhcp_retry_deadline(
					timer_read_milliseconds(),client->lease_deadline
				);
			}
		}else if(!r)rollback=true;
		spinlock_unlock(&dhcp_lock);
		if(rollback)dhcp_lease_expire(action);
		if(configured)log_info(
			"%s: DHCP lease %u.%u.%u.%u/%u",address.name,
			(unsigned)(ntohl(address.address)>>24),(unsigned)((ntohl(address.address)>>16)&0xff),
			(unsigned)((ntohl(address.address)>>8)&0xff),(unsigned)(ntohl(address.address)&0xff),address.prefix_length
		);
	}else if(action->type==DHCP_ACTION_EXPIRE){
		dhcp_lease_expire(action);
		spinlock_lock(&dhcp_lock);
		client=dhcp_find_locked(action->dev);
		if(client&&client->lease_id==action->lease_id){
			client->address_owned=false;
			client->default_route_owned=false;
		}
		spinlock_unlock(&dhcp_lock);
	}
	(void)r;
	spinlock_lock(&dhcp_lock);
	if(dhcp_active_device==action->dev)dhcp_active_device=NULL;
	spinlock_unlock(&dhcp_lock);
	wait_queue_wake_all(&dhcp_wait);
	netdev_put(action->dev);
	action->dev=NULL;
}

static void dhcp_client_release_owned(dhcp_client*client){
	dhcp_action action;
	if(!client||(!client->address_owned&&!client->default_route_owned))return;
	memzero(&action,sizeof(action));
	action.dev=client->dev;
	action.offered_address=client->offered_address;
	action.netmask=client->netmask;
	action.router=client->router;
	action.lease_id=client->lease_id;
	action.address_owned=client->address_owned;
	action.default_route_owned=client->default_route_owned;
	dhcp_lease_expire(&action);
	client->address_owned=false;
	client->default_route_owned=false;
}

static void dhcp_scan(void){
	net_device_info*devices=NULL;
	uint32_t*addresses=NULL;
	size_t total=0,written=0;
	dhcp_client*removed=NULL;
	if(netdev_snapshot(NULL,0,NULL,&total)!=0)return;
	if(total){
		devices=calloc(total,sizeof(*devices));
		if(!devices)return;
	}
	if(netdev_snapshot(devices,total,&written,NULL)!=0){
		free(devices);
		return;
	}
	if(written){
		addresses=calloc(written,sizeof(*addresses));
		if(!addresses){
			free(devices);
			return;
		}
	}
	for(size_t i=0;i<written;i++){
		net_device*dev;
		dhcp_client*allocated;
		ipv4_address_info address;
		if(devices[i].type!=ARPHRD_ETHER||!(devices[i].flags&NETDEV_F_UP))continue;
		dev=netdev_get_by_index(devices[i].ifindex);
		if(!dev)continue;
		if(ipv4_address_get(dev,&address)==0){
			addresses[i]=address.address;
			netdev_put(dev);
			continue;
		}
		allocated=zalloc(sizeof(*allocated));
		if(!allocated){
			netdev_put(dev);
			continue;
		}
		allocated->dev=dev;
		memcpy(allocated->hardware,devices[i].dev_addr,ETH_ALEN);
		allocated->state=DHCP_STATE_INIT;
		spinlock_lock(&dhcp_lock);
		if(dhcp_client_count<DHCP_CLIENT_MAX&&!dhcp_find_locked(dev)){
			allocated->lease_id=++dhcp_next_lease_id;
			if(!allocated->lease_id)allocated->lease_id=++dhcp_next_lease_id;
			allocated->next=dhcp_clients;
			dhcp_clients=allocated;
			dhcp_client_count++;
			allocated=NULL;
		}
		spinlock_unlock(&dhcp_lock);
		dhcp_client_free(allocated);
	}
	spinlock_lock(&dhcp_lock);
	for(dhcp_client**at=&dhcp_clients;*at;){
		bool keep=false;
		if(dhcp_active_device==(*at)->dev){
			at=&(*at)->next;
			continue;
		}
		for(size_t i=0;i<written;i++){
			bool present;
			present=devices[i].ifindex==(*at)->dev->ifindex&&devices[i].type==ARPHRD_ETHER;
			present=present&&(devices[i].flags&NETDEV_F_UP);
			if(!present)continue;
			if(addresses[i])keep=(*at)->address_owned&&ipv4_address_owned(
				(*at)->dev,(*at)->offered_address,(*at)->lease_id
			);
			else keep=(*at)->state!=DHCP_STATE_BOUND&&!(*at)->address_owned;
			break;
		}
		if(keep){
			at=&(*at)->next;
			continue;
		}
		dhcp_client*client=*at;
		*at=client->next;
		client->next=removed;
		removed=client;
		dhcp_client_count--;
	}
	spinlock_unlock(&dhcp_lock);
	while(removed){
		dhcp_client*client=removed;
		removed=removed->next;
		dhcp_client_release_owned(client);
		dhcp_client_free(client);
	}
	free(addresses);
	free(devices);
}

static int dhcp_worker(void*arg){
	dhcp_action action;
	(void)arg;
	for(;;){
		dhcp_scan();
		while(dhcp_next_action(timer_read_milliseconds(),&action))dhcp_execute_action(&action);
		(void)sched_handoff_wait(&dhcp_wait,NULL,NULL,DHCP_SCAN_MS);
	}
	return 0;
}

void ipv4_dhcp_device_cleanup(net_device*dev){
	dhcp_client**at,*removed=NULL;
	bool active;
	if(!dev)return;
	do{
		spinlock_lock(&dhcp_lock);
		active=dhcp_active_device==dev;
		spinlock_unlock(&dhcp_lock);
		if(active)task_yield();
	}while(active);
	spinlock_lock(&dhcp_lock);
	for(at=&dhcp_clients;*at;){
		if((*at)->dev!=dev){
			at=&(*at)->next;
			continue;
		}
		dhcp_client*client=*at;
		*at=client->next;
		client->next=removed;
		removed=client;
		dhcp_client_count--;
	}
	spinlock_unlock(&dhcp_lock);
	while(removed){
		dhcp_client*client=removed;
		removed=removed->next;
		dhcp_client_release_owned(client);
		dhcp_client_free(client);
	}
}

int ipv4_dns_snapshot(ipv4_dns_info*out,size_t capacity,size_t*written,size_t*total){
	size_t used=0,count=0;
	if(unlikely(!written||!total||(capacity&&!out)))RET(EINVAL);
	spinlock_lock(&dhcp_lock);
	for(dhcp_client*client=dhcp_clients;client;client=client->next){
		if(client->state!=DHCP_STATE_BOUND)continue;
		for(size_t i=0;i<client->dns_count;i++){
			ipv4_dns_info info={
				.ifindex=client->dev->ifindex,
				.address=client->dns[i],
			};
			if(used<capacity)out[used++]=info;
			count++;
		}
	}
	spinlock_unlock(&dhcp_lock);
	*written=used;
	*total=count;
	return 0;
}

static void dhcp_init(void){
	int r=dhcp_packet_register();
	if(r&&r!=EEXIST)log_warn("register DHCP packet handler failed: %s",strerror(r));
	dhcp_worker_task=task_create_kernel_ex("dhcp-client",dhcp_worker,NULL,TASK_PRIORITY_DEFAULT,false);
	if(!dhcp_worker_task){
		log_warn("create DHCP worker failed: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(dhcp_worker_task))!=0){
		log_warn("start DHCP worker failed: %s",strerror(r));
		task_free(dhcp_worker_task);
		dhcp_worker_task=NULL;
	}
}
KERNEL_CONSTRUCTOR(dhcp_init);
