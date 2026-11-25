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
#include<ctype.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<net/if_arp.h>
#include<kernel/core/kernel.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/event.h>
#include "tx-queue.h"

/* TX completion IRQs can acquire device references. */
static spinlock netdev_lock=spinlock_initiator;
static net_device*netdev_list;
static net_device*loopback_dev;
static netdev_unregister_notifier*unregister_notifiers;
static uint32_t next_ifindex=1;
static uint32_t next_incarnation=1;
static size_t unregister_notifier_count;
#ifdef CONFIG_FULL_SELFTEST
static net_device*selftest_probe_dev;
static task*selftest_probe_task;
static int selftest_probe_delta;
static void selftest_probe_get(net_device*dev){
	if(
		dev==selftest_probe_dev&&
		task_current()==selftest_probe_task
	)selftest_probe_delta++;
}
static void selftest_probe_put(net_device*dev){
	if(
		dev==selftest_probe_dev&&
		task_current()==selftest_probe_task
	)selftest_probe_delta--;
}
#endif

static bool is_loopback(net_device*dev){
	return (__atomic_load_n(&dev->flags,__ATOMIC_ACQUIRE)&NETDEV_F_LOOPBACK)||
		dev->type==ARPHRD_LOOPBACK;
}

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

static uint32_t allocate_incarnation_locked(void){
	uint32_t value=next_incarnation++;
	if(!value)value=next_incarnation++;
	return value;
}

void netdev_event_raise(
	net_device*dev,netdev_event_type type,const char*kind
){
	netdev_event event={.type=type,.dev=dev,.kind=kind};
	if(!dev)return;
	FOREACH_INITDATA(INITDATA_NET_OBSERVER,item){
		const netdev_event_observer*observer=item.data->value;
		if(observer&&observer->event)observer->event(&event);
	}
}

static bool name_valid(const char*name,bool allow_pattern){
	bool pattern=false;
	size_t length;
	if(!name||!name[0])return false;
	if((length=strnlen(name,NETDEV_NAME_LEN))>=NETDEV_NAME_LEN)return false;
	if((length==1&&name[0]=='.')||(length==2&&name[0]=='.'&&name[1]=='.'))return false;
	for(size_t i=0;i<length;i++){
		unsigned char value=(unsigned char)name[i];
		if(value=='/'||value==':'||isspace(value))return false;
		if(value!='%')continue;
		if(!allow_pattern||pattern||i+1>=length||name[i+1]!='d')return false;
		pattern=true;
		i++;
	}
	return true;
}

static void netdev_carrier_work(work_struct*work){
	net_device*dev=container_of_work(work,net_device,carrier_work);
	netdev_notify_changed(dev);
	netdev_event_raise(dev,NETDEV_EVENT_CHANGE,"link");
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
	if(unlikely(!name||!ops||!ops->start_xmit))
		EPRET(EINVAL);
	if(unlikely(strnlen(name,NETDEV_NAME_LEN)>=NETDEV_NAME_LEN))
		EPRET(ENAMETOOLONG);
	if(unlikely(!name_valid(name,true)))EPRET(EINVAL);
	if(unlikely(private_size>SIZE_MAX-sizeof(*dev)))EPRET(EOVERFLOW);
	bytes=sizeof(*dev)+private_size;
	if(unlikely(!(dev=zalloc(bytes))))return NULL;
	spinlock_init(&dev->lock);
	spinlock_init(&dev->tx_lock);
	mutex_init(&dev->lifecycle_lock,"netdev-lifecycle");
	INIT_WORK(&dev->carrier_work,netdev_carrier_work);
	dev->tx_wait=(wait_queue)wait_queue_initiator("netdev-tx");
	dev->tx_ready_wait=(wait_queue)wait_queue_initiator("netdev-tx-ready");
	strlcpy(dev->name,name,sizeof(dev->name));
	dev->ops=ops;
	dev->mtu=NETDEV_DEFAULT_MTU;
	dev->tx_queue_len=1000;
	dev->speed=NETDEV_SPEED_UNKNOWN;
	dev->duplex=NETDEV_DUPLEX_UNKNOWN;
	dev->private_size=private_size;
	dev->private=private_size?(void*)(dev+1):NULL;
	dev->refcnt=1;
	return dev;
}

enum{NETDEV_NOTIFY_REMOVE,NETDEV_NOTIFY_CHANGE,NETDEV_NOTIFY_ADD};

static void netdev_run_notifiers(net_device*dev,unsigned event){
	netdev_unregister_notifier*snapshot[NETDEV_RX_HANDLERS_MAX],*notifier;
	size_t i=0;
	uintn_t flags;
	if(unlikely(!dev))return;
	flags=spinlock_lock_irqsave(&netdev_lock);
	for(
		notifier=unregister_notifiers;notifier&&i<ARRAYLEN(snapshot);
		notifier=notifier->next
	)
		if(notifier->registered){
			notifier->active++;
			snapshot[i++]=notifier;
		}
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	for(size_t n=0;n<i;n++){
		netdev_unregister_notify_fn fn;
		notifier=snapshot[n];
		if((fn=event==NETDEV_NOTIFY_ADD?notifier->added:
			event==NETDEV_NOTIFY_CHANGE?notifier->changed:notifier->notify))fn(dev);
		flags=spinlock_lock_irqsave(&netdev_lock);
		WARN_ON(!notifier->active);
		if(notifier->active)notifier->active--;
		spinlock_unlock_irqrestore(&netdev_lock,flags);
	}
}

void netdev_notify_changed(net_device*dev){
	netdev_run_notifiers(dev,NETDEV_NOTIFY_CHANGE);
}

net_device*netdev_get(net_device*dev){
	uintn_t flags;
	if(unlikely(!dev))return NULL;
	flags=spinlock_lock_irqsave(&netdev_lock);
	if(unlikely(!dev->refcnt))dev=NULL;
	else{
		dev->refcnt++;
#ifdef CONFIG_FULL_SELFTEST
		selftest_probe_get(dev);
#endif
	}
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	return dev;
}

void netdev_put(net_device*dev){
	bool release=false;
	uintn_t flags;
	if(unlikely(!dev))return;
	flags=spinlock_lock_irqsave(&netdev_lock);
	if(WARN_ON(!dev->refcnt)){
		spinlock_unlock_irqrestore(&netdev_lock,flags);
		return;
	}
	if(--dev->refcnt==0){
		if(WARN_ON(dev->registered))dev->refcnt++;
		else release=true;
	}
#ifdef CONFIG_FULL_SELFTEST
	selftest_probe_put(dev);
#endif
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	if(release)free(dev);
}

#ifdef CONFIG_FULL_SELFTEST
void netdev_selftest_ref_probe_start(net_device*dev){
	uintn_t flags;
	flags=spinlock_lock_irqsave(&netdev_lock);
	selftest_probe_dev=dev;
	selftest_probe_task=dev?task_current():NULL;
	selftest_probe_delta=0;
	spinlock_unlock_irqrestore(&netdev_lock,flags);
}

int netdev_selftest_ref_probe_stop(void){
	uintn_t flags;
	int delta;
	flags=spinlock_lock_irqsave(&netdev_lock);
	delta=selftest_probe_delta;
	selftest_probe_dev=NULL;
	selftest_probe_task=NULL;
	selftest_probe_delta=0;
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	return delta;
}
#endif

void*netdev_priv(net_device*dev){
	return dev?dev->private:NULL;
}

int netdev_register(net_device*dev){
	int r;
	uint32_t index;
	uintn_t flags,registry_flags;
	if(
		unlikely(
			!dev||!dev->ops||!dev->ops->start_xmit||!name_valid(dev->name,true)
		)
	)RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	registry_flags=spinlock_lock_irqsave(&netdev_lock);
	if(dev->registered){
		r=EEXIST;
		goto done;
	}
	if((r=assign_name_locked(dev))!=0)goto done;
	if(!(index=allocate_ifindex_locked())){
		r=ENFILE;
		goto done;
	}
	dev->ifindex=index;
	dev->incarnation=allocate_incarnation_locked();
	dev->next=netdev_list;
	netdev_list=dev;
	flags=spinlock_lock_irqsave(&dev->lock);
	dev->rx_user_flags=dev->flags&(
		NETDEV_F_PROMISC|NETDEV_F_ALLMULTI|NETDEV_F_NOARP
	);
	dev->tx_blocked=false;
	dev->tx_stopped=false;
	dev->rx_blocked=false;
	dev->stop_pending=false;
	dev->tx_active=dev->rx_active=0;
	dev->registered=true;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	dev->refcnt++; /* registry reference */
	if(!loopback_dev&&is_loopback(dev)){
		loopback_dev=dev;
		dev->refcnt++;
	}
	r=0;
	done:
	spinlock_unlock_irqrestore(&netdev_lock,registry_flags);
	mutex_unlock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	netdev_run_notifiers(dev,NETDEV_NOTIFY_ADD);
	netdev_event_raise(dev,NETDEV_EVENT_ADD,"added");
	return 0;
}

static int netdev_unregister_inner(net_device*dev,bool wait){
	net_device**at;
	bool stop,drop_loopback=false,was_running;
	uintn_t dev_flags,tx_flags,registry_flags;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	r=wait?mutex_lock_uninterruptible(&dev->lifecycle_lock):mutex_lock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
	registry_flags=spinlock_lock_irqsave(&netdev_lock);
	for(at=&netdev_list;*at&&*at!=dev;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&netdev_lock,registry_flags);
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		mutex_unlock(&dev->lifecycle_lock);
		RET(ENOENT);
	}
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	stop=has_bit(dev->flags,NETDEV_F_UP)||dev->stop_pending;
	was_running=has_bit(dev->flags,NETDEV_F_RUNNING);
	dev->tx_blocked=true;
	dev->tx_stopped=true;
	dev->rx_blocked=true;
	dev->stop_pending=stop;
	dev->flags&=~(NETDEV_F_UP|NETDEV_F_RUNNING);
	if(was_running)(void)schedule_work(&dev->carrier_work);
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	spinlock_unlock_irqrestore(&netdev_lock,registry_flags);
	(void)wait_queue_wake_all(&dev->tx_ready_wait);
	/* The state is already down, so no new TX or RX callback can enter. Drain
	 * callbacks before stopping the driver, but do not let a pending signal abort an
	 * irreversible unregister operation. */
	while(dev->tx_active||dev->rx_active){
		if(wait_queue_wait_guarded_irqsave(
			&dev->tx_wait,&dev->tx_lock,&tx_flags
		)==0)continue;
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		task_yield();
		tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
	}
	spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	netdev_tx_queue_purge(dev);
	if(stop&&dev->ops->stop)r=dev->ops->stop(dev);
	if(r<0)r=-r;
	if(r){
		/* The driver may have stopped only part of its machinery.  Keep the
		 * device published and retain the registry reference so its owner can
		 * retry without either a dangling private area or a false UP state. */
		dev_flags=spinlock_lock_irqsave(&dev->lock);
		dev->stop_pending=true;
		was_running=has_bit(dev->flags,NETDEV_F_RUNNING);
		dev->flags&=~(NETDEV_F_UP|NETDEV_F_RUNNING);
		if(was_running)(void)schedule_work(&dev->carrier_work);
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		mutex_unlock(&dev->lifecycle_lock);
		return SETERR(r);
	}
	registry_flags=spinlock_lock_irqsave(&netdev_lock);
	for(at=&netdev_list;*at&&*at!=dev;at=&(*at)->next);
	if(unlikely(!*at)){
		spinlock_unlock_irqrestore(&netdev_lock,registry_flags);
		mutex_unlock(&dev->lifecycle_lock);
		RET(ENOENT);
	}
	*at=dev->next;
	dev->next=NULL;
	if(loopback_dev==dev){
		loopback_dev=NULL;
		drop_loopback=true;
		for(at=&netdev_list;*at;at=&(*at)->next)
			if(is_loopback(*at)){
				loopback_dev=*at;
				loopback_dev->refcnt++;
				break;
			}
	}
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	dev->registered=false;
	dev->stop_pending=false;
	dev->flags&=~(NETDEV_F_UP|NETDEV_F_RUNNING);
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	spinlock_unlock_irqrestore(&netdev_lock,registry_flags);
	(void)cancel_work_sync(&dev->carrier_work);
	netdev_run_notifiers(dev,NETDEV_NOTIFY_REMOVE);
	netdev_event_raise(dev,NETDEV_EVENT_REMOVE,"removed");
	/* Dynamic receive-mode ownership ends with this device registration. */
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	dev->promiscuity=0;
	dev->allmulti=0;
	dev->flags=(dev->flags&~(NETDEV_F_PROMISC|NETDEV_F_ALLMULTI))|
		(dev->rx_user_flags&(NETDEV_F_PROMISC|NETDEV_F_ALLMULTI));
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	mutex_unlock(&dev->lifecycle_lock);
	netdev_put(dev);
	if(drop_loopback)netdev_put(dev);
	if(r)return SETERR(r);
	return 0;
}

int netdev_unregister(net_device*dev){
	return netdev_unregister_inner(dev,false);
}

int netdev_unregister_uninterruptible(net_device*dev){
	return netdev_unregister_inner(dev,true);
}

int netdev_register_unregister_notifier(netdev_unregister_notifier*notifier){
	uintn_t flags;
	if(unlikely(!notifier||!notifier->notify))RET(EINVAL);
	flags=spinlock_lock_irqsave(&netdev_lock);
	for(netdev_unregister_notifier*it=unregister_notifiers;it;it=it->next)
		if(it==notifier){
			spinlock_unlock_irqrestore(&netdev_lock,flags);
			RET(EEXIST);
		}
	if(unregister_notifier_count>=NETDEV_RX_HANDLERS_MAX){
		spinlock_unlock_irqrestore(&netdev_lock,flags);
		RET(ENOSPC);
	}
	notifier->next=unregister_notifiers;
	notifier->active=0;
	notifier->registered=true;
	unregister_notifiers=notifier;
	unregister_notifier_count++;
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	return 0;
}

int netdev_unregister_unregister_notifier(netdev_unregister_notifier*notifier){
	netdev_unregister_notifier**at;
	uintn_t flags;
	if(unlikely(!notifier))RET(EINVAL);
	flags=spinlock_lock_irqsave(&netdev_lock);
	for(at=&unregister_notifiers;*at&&*at!=notifier;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&netdev_lock,flags);
		RET(ENOENT);
	}
	if(notifier->active){
		spinlock_unlock_irqrestore(&netdev_lock,flags);
		RET(EBUSY);
	}
	*at=notifier->next;
	notifier->next=NULL;
	notifier->registered=false;
	if(unregister_notifier_count)unregister_notifier_count--;
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	return 0;
}

net_device*netdev_get_by_name(const char*name){
	net_device*dev;
	uintn_t flags;
	if(unlikely(!name||!name[0]))EPRET(EINVAL);
	flags=spinlock_lock_irqsave(&netdev_lock);
	dev=find_name_locked(name);
	if(dev){
		dev->refcnt++;
#ifdef CONFIG_FULL_SELFTEST
		selftest_probe_get(dev);
#endif
	}
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	if(!dev)SETERR(ENODEV);
	return dev;
}

net_device*netdev_get_loopback(void){
	net_device*dev;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&netdev_lock);
	dev=loopback_dev;
	if(dev){
		dev->refcnt++;
#ifdef CONFIG_FULL_SELFTEST
		selftest_probe_get(dev);
#endif
	}
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	if(!dev)SETERR(ENODEV);
	return dev;
}

net_device*netdev_get_by_index(uint32_t ifindex){
	net_device*dev;
	uintn_t flags;
	if(unlikely(!ifindex))EPRET(EINVAL);
	flags=spinlock_lock_irqsave(&netdev_lock);
	dev=find_index_locked(ifindex);
	if(dev){
		dev->refcnt++;
#ifdef CONFIG_FULL_SELFTEST
		selftest_probe_get(dev);
#endif
	}
	spinlock_unlock_irqrestore(&netdev_lock,flags);
	if(!dev)SETERR(ENODEV);
	return dev;
}

static void fill_info_locked(net_device*dev,net_device_info*info){
	memzero(info,sizeof(*info));
	strlcpy(info->name,dev->name,sizeof(info->name));
	info->ifindex=dev->ifindex;
	info->incarnation=dev->incarnation;
	info->flags=dev->flags;
	info->mtu=dev->mtu;
	info->tx_queue_len=dev->tx_queue_len;
	info->speed=dev->speed;
	info->type=dev->type;
	info->addr_len=dev->addr_len;
	info->duplex=dev->duplex;
	memcpy(info->dev_addr,dev->dev_addr,sizeof(info->dev_addr));
	info->stats=dev->stats;
	info->hw_features=dev->hw_features;
	info->features=dev->features;
	info->gso_max_size=dev->gso_max_size;
	info->gso_max_segments=dev->gso_max_segments;
}

int netdev_get_info(net_device*dev,net_device_info*info){
	uintn_t flags;
	if(unlikely(!dev||!info))RET(EINVAL);
	flags=spinlock_lock_irqsave(&dev->lock);
	fill_info_locked(dev,info);
	spinlock_unlock_irqrestore(&dev->lock,flags);
	return 0;
}

int netdev_snapshot(
	net_device_info*out,size_t capacity,size_t*written,size_t*total
){
	net_device*dev;
	size_t count=0,used=0;
	uintn_t registry_flags;
	if(unlikely(capacity&&!out))RET(EINVAL);
	registry_flags=spinlock_lock_irqsave(&netdev_lock);
	for(dev=netdev_list;dev;dev=dev->next){
		if(used<capacity){
			uintn_t flags=spinlock_lock_irqsave(&dev->lock);
			fill_info_locked(dev,&out[used]);
			spinlock_unlock_irqrestore(&dev->lock,flags);
			used++;
		}
		count++;
	}
	spinlock_unlock_irqrestore(&netdev_lock,registry_flags);
	if(written)*written=used;
	if(total)*total=count;
	return 0;
}

int netdev_set_name(net_device*dev,const char*name){
	int r=0;
	uintn_t flags,registry_flags;
	if(unlikely(!dev||!name_valid(name,false)))RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	registry_flags=spinlock_lock_irqsave(&netdev_lock);
	if(!dev->registered)r=ENODEV;
	else if(find_name_locked(name)&&strcmp(dev->name,name))r=EEXIST;
	else{
		flags=spinlock_lock_irqsave(&dev->lock);
		strlcpy(dev->name,name,sizeof(dev->name));
		spinlock_unlock_irqrestore(&dev->lock,flags);
	}
	spinlock_unlock_irqrestore(&netdev_lock,registry_flags);
	mutex_unlock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	return 0;
}
