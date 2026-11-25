/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Network interface runtime configuration.
 */

#define TAG "netdev-settings"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<linux/if_ether.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/event.h>
#include "tx-queue.h"

#ifdef CONFIG_SELFTEST
void(*netdev_test_carrier_hook)(net_device*dev);
#endif

static int netdev_callback_begin(net_device*dev){
	uintn_t dev_flags,tx_flags;
	int r;
	if(unlikely(!dev))return EINVAL;
	tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		return ENODEV;
	}
	dev->tx_blocked=true;
	dev->rx_blocked=true;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	while(dev->tx_active||dev->rx_active){
		r=wait_queue_wait_guarded_irqsave(&dev->tx_wait,&dev->tx_lock,&tx_flags);
		if(r){
			dev_flags=spinlock_lock_irqsave(&dev->lock);
			dev->tx_blocked=false;
			dev->rx_blocked=false;
			spinlock_unlock_irqrestore(&dev->lock,dev_flags);
			spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
			netdev_tx_queue_kick(dev);
			return r;
		}
	}
	spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	return 0;
}

static void netdev_callback_end(net_device*dev){
	uintn_t flags,dev_flags;
	if(unlikely(!dev))return;
	flags=spinlock_lock_irqsave(&dev->tx_lock);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	dev->tx_blocked=false;
	dev->rx_blocked=false;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	spinlock_unlock_irqrestore(&dev->tx_lock,flags);
	netdev_tx_queue_kick(dev);
}

int netdev_set_up(net_device*dev,bool up){
	bool current,pending,need_stop,was_running,changed;
	uintn_t dev_flags,tx_flags;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		mutex_unlock(&dev->lifecycle_lock);
		RET(ENODEV);
	}
	current=has_bit(dev->flags,NETDEV_F_UP);
	pending=dev->stop_pending;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	need_stop=pending||(!up&&current);
	if(current==up&&!need_stop){
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		mutex_unlock(&dev->lifecycle_lock);
		return 0;
	}
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	dev->tx_blocked=true;
	if(need_stop)dev->rx_blocked=true;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	while(dev->tx_active||(need_stop&&dev->rx_active)){
		r=wait_queue_wait_guarded_irqsave(&dev->tx_wait,&dev->tx_lock,&tx_flags);
		if(r){
			dev_flags=spinlock_lock_irqsave(&dev->lock);
			dev->tx_blocked=false;
			if(need_stop)dev->rx_blocked=false;
			spinlock_unlock_irqrestore(&dev->lock,dev_flags);
			spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
			mutex_unlock(&dev->lifecycle_lock);
			netdev_tx_queue_kick(dev);
			return SETERR(r);
		}
	}
	spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	if(need_stop){
		dev_flags=spinlock_lock_irqsave(&dev->lock);
		was_running=has_bit(dev->flags,NETDEV_F_RUNNING);
		dev->flags&=~(NETDEV_F_UP|NETDEV_F_RUNNING);
		dev->stop_pending=true;
		if(was_running)(void)schedule_work(&dev->carrier_work);
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		netdev_tx_queue_purge(dev);
		if(dev->ops->stop&&(r=dev->ops->stop(dev))!=0){
			if(r<0)r=-r;
			dev_flags=spinlock_lock_irqsave(&dev->lock);
			was_running=has_bit(dev->flags,NETDEV_F_RUNNING);
			dev->flags&=~(NETDEV_F_UP|NETDEV_F_RUNNING);
			if(was_running)(void)schedule_work(&dev->carrier_work);
			spinlock_unlock_irqrestore(&dev->lock,dev_flags);
			goto out;
		}
		dev_flags=spinlock_lock_irqsave(&dev->lock);
		dev->stop_pending=false;
		dev->rx_blocked=false;
		dev->tx_stopped=false;
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		(void)wait_queue_wake_all(&dev->tx_ready_wait);
	}
	if(up){
		if(dev->ops->open&&(r=dev->ops->open(dev))!=0)goto out;
		tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
		dev_flags=spinlock_lock_irqsave(&dev->lock);
		if(dev->registered){
			dev->flags|=NETDEV_F_UP;
			dev->rx_blocked=false;
			dev->tx_stopped=false;
		}
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
		(void)wait_queue_wake_all(&dev->tx_ready_wait);
		dev->tx_blocked=false;
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	}else{
		tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
		dev->tx_blocked=false;
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
	}
	out:
	if(r<0)r=-r;
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	pending=dev->stop_pending;
	changed=current!=has_bit(dev->flags,NETDEV_F_UP);
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	if(r&&!pending){
		tx_flags=spinlock_lock_irqsave(&dev->tx_lock);
		dev->tx_blocked=false;
		spinlock_unlock_irqrestore(&dev->tx_lock,tx_flags);
		dev_flags=spinlock_lock_irqsave(&dev->lock);
		dev->rx_blocked=false;
		spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	}
	mutex_unlock(&dev->lifecycle_lock);
	netdev_tx_queue_kick(dev);
	if(changed)netdev_event_raise(dev,NETDEV_EVENT_ADMIN,"link");
	if(r)return SETERR(r);
	return 0;
}

int netdev_set_carrier(net_device*dev,bool carrier){
	uintn_t flags;
	bool changed;
	if(unlikely(!dev))RET(EINVAL);
	flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->lock,flags);
		RET(ENODEV);
	}
	changed=!!(dev->flags&NETDEV_F_RUNNING)!=carrier;
	if(carrier)dev->flags|=NETDEV_F_RUNNING;
	else dev->flags&=~NETDEV_F_RUNNING;
	if(changed)(void)schedule_work(&dev->carrier_work);
	spinlock_unlock_irqrestore(&dev->lock,flags);
#ifdef CONFIG_SELFTEST
	if(netdev_test_carrier_hook)netdev_test_carrier_hook(dev);
#endif
	return 0;
}

bool netdev_default_route_up(net_device*dev){
	const uint32_t up=NETDEV_F_UP|NETDEV_F_RUNNING;
	uintn_t flags=spinlock_lock_irqsave(&dev->lock);
	bool ready=dev->registered&&(dev->flags&up)==up;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	return ready;
}

bool netdev_default_route_better(uint32_t metric,unsigned priority,
	uint32_t ifindex,uint32_t best_metric,unsigned best_priority,
	uint32_t best_ifindex){
	if(metric!=best_metric)return metric<best_metric;
	if(priority!=best_priority)return priority>best_priority;
	return ifindex<best_ifindex;
}

int netdev_set_link_settings(
	net_device*dev,uint32_t speed,uint8_t duplex
){
	uintn_t flags;
	if(
		unlikely(
			!dev||(speed!=NETDEV_SPEED_UNKNOWN&&speed>INT_MAX)||
			(duplex!=NETDEV_DUPLEX_HALF&&duplex!=NETDEV_DUPLEX_FULL&&
			 duplex!=NETDEV_DUPLEX_UNKNOWN)
		)
	)RET(EINVAL);
	flags=spinlock_lock_irqsave(&dev->lock);
	dev->speed=speed;
	dev->duplex=duplex;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	return 0;
}

int netdev_set_mtu(net_device*dev,uint32_t mtu){
	uintn_t flags;
	bool changed=false;
	int r=0;
	if(unlikely(!dev||mtu==0))RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	if((r=netdev_callback_begin(dev))!=0)goto out;
	flags = spinlock_lock_irqsave(&dev->lock);
	changed = dev->mtu != mtu;
	spinlock_unlock_irqrestore(&dev->lock, flags);
	if (changed)
		netdev_tx_queue_purge(dev);
	if(dev->ops->set_mtu&&(r=dev->ops->set_mtu(dev,mtu))!=0)goto unblock;
	flags=spinlock_lock_irqsave(&dev->lock);
	dev->mtu=mtu;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	unblock:
	netdev_callback_end(dev);
	out:
	mutex_unlock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	// what is stacked on it follows, once nothing of dev's is held
	if(changed){
		netdev_notify_changed(dev);
		netdev_event_raise(dev,NETDEV_EVENT_CHANGE,"link");
	}
	return 0;
}

int netdev_set_tx_queue_len(net_device*dev,uint32_t length){
	uintn_t flags;
	if(unlikely(!dev))RET(EINVAL);
	flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->lock,flags);
		RET(ENODEV);
	}
	// queued, a loop of links would refill itself for ever, its depth no longer counted
	if(dev->no_queue&&length){
		spinlock_unlock_irqrestore(&dev->lock,flags);
		RET(EOPNOTSUPP);
	}
	dev->tx_queue_len=length;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	return 0;
}

int netdev_set_features(net_device*dev,uint64_t features){
	uint64_t current,mutable;
	uintn_t flags;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	if((r=netdev_callback_begin(dev))!=0)goto done;
	flags=spinlock_lock_irqsave(&dev->lock);
	current=dev->features;
	mutable=dev->hw_features;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	if((features^current)&~mutable){
		r=EOPNOTSUPP;
		goto unblock;
	}
	if(features==current)goto unblock;
	netdev_tx_queue_purge(dev);
	if(dev->ops->set_features&&(r=dev->ops->set_features(dev,features))!=0)goto unblock;
	flags=spinlock_lock_irqsave(&dev->lock);
	dev->features=features;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	unblock:
	netdev_callback_end(dev);
	done:
	mutex_unlock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	return 0;
}

int netdev_set_flags(net_device*dev,uint32_t flags,uint32_t mask){
	uint32_t changeable=NETDEV_F_PROMISC|NETDEV_F_ALLMULTI|NETDEV_F_NOARP;
	uint32_t old,next,user;
	uintn_t lock_flags;
	int r=0;
	if(unlikely(!dev||has_bit(mask,NETDEV_F_UP)))RET(EINVAL);
	if(unlikely(mask&~changeable))RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	if((r=netdev_callback_begin(dev))!=0)goto done;
	lock_flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->lock,lock_flags);
		r=ENODEV;
		goto unblock;
	}
	old=dev->flags;
	user=(dev->rx_user_flags&~mask)|(flags&mask);
	next=(old&~changeable)|(user&changeable);
	if(dev->promiscuity)next|=NETDEV_F_PROMISC;
	if(dev->allmulti)next|=NETDEV_F_ALLMULTI;
	spinlock_unlock_irqrestore(&dev->lock,lock_flags);
	if(next==old){
		lock_flags=spinlock_lock_irqsave(&dev->lock);
		dev->rx_user_flags=user;
		spinlock_unlock_irqrestore(&dev->lock,lock_flags);
		goto unblock;
	}
	if(dev->ops->set_rx_mode&&(r=dev->ops->set_rx_mode(dev,next))!=0)goto unblock;
	lock_flags=spinlock_lock_irqsave(&dev->lock);
	dev->rx_user_flags=user;
	dev->flags=next;
	spinlock_unlock_irqrestore(&dev->lock,lock_flags);
	unblock:
	netdev_callback_end(dev);
	done:
	mutex_unlock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	return 0;
}

static int netdev_vlan_rx_update(
	net_device*dev,uint16_t protocol,uint16_t vid,bool add
){
	uintn_t flags;
	bool registered;
	int r;
	if(
		unlikely(
			!dev||vid>0x0fffU||
			(protocol!=ETH_P_8021Q&&protocol!=ETH_P_8021AD)
		)
	)RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	flags=spinlock_lock_irqsave(&dev->lock);
	registered=dev->registered;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	if(!registered)r=ENODEV;
	else if(add&&dev->ops->vlan_rx_add_vid)
		r=dev->ops->vlan_rx_add_vid(dev,protocol,vid);
	else if(!add&&dev->ops->vlan_rx_kill_vid)
		r=dev->ops->vlan_rx_kill_vid(dev,protocol,vid);
	else r=EOPNOTSUPP;
	mutex_unlock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	return 0;
}

int netdev_vlan_rx_add_vid(
	net_device*dev,uint16_t protocol,uint16_t vid
){
	return netdev_vlan_rx_update(dev,protocol,vid,true);
}

int netdev_vlan_rx_kill_vid(
	net_device*dev,uint16_t protocol,uint16_t vid
){
	return netdev_vlan_rx_update(dev,protocol,vid,false);
}

int netdev_change_rx_mode(net_device*dev,uint32_t flag,int delta){
	unsigned current,next_count;
	uint32_t old,next;
	uintn_t lock_flags;
	bool invalid;
	int r=0;
	invalid=!dev||(flag!=NETDEV_F_PROMISC&&flag!=NETDEV_F_ALLMULTI);
	invalid=invalid||(delta!=1&&delta!=-1);
	if(unlikely(invalid))RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	if((r=netdev_callback_begin(dev))!=0)goto done;
	lock_flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->lock,lock_flags);
		r=ENODEV;
		goto unblock;
	}
	current=flag==NETDEV_F_PROMISC?dev->promiscuity:dev->allmulti;
	if(delta<0&&!current){
		spinlock_unlock_irqrestore(&dev->lock,lock_flags);
		r=ENOENT;
		goto unblock;
	}
	if(delta>0&&current==UINT_MAX){
		spinlock_unlock_irqrestore(&dev->lock,lock_flags);
		r=EOVERFLOW;
		goto unblock;
	}
	next_count=delta>0?current+1:current-1;
	old=next=dev->flags;
	if(next_count)next|=flag;
	else if(!has_bit(dev->rx_user_flags,flag))next&=~flag;
	spinlock_unlock_irqrestore(&dev->lock,lock_flags);
	if(next!=old&&dev->ops->set_rx_mode&&(r=dev->ops->set_rx_mode(dev,next))!=0)goto unblock;
	lock_flags=spinlock_lock_irqsave(&dev->lock);
	if(flag==NETDEV_F_PROMISC)dev->promiscuity=next_count;
	else dev->allmulti=next_count;
	dev->flags=next;
	spinlock_unlock_irqrestore(&dev->lock,lock_flags);
	unblock:
	netdev_callback_end(dev);
	done:
	mutex_unlock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	return 0;
}

int netdev_set_address(net_device*dev,const void*address,size_t length){
	int r=0;
	bool registered;
	bool blocked=false;
	bool changed=false;
	uintn_t dev_flags;
	if(unlikely(!dev||(!address&&length)||length>NETDEV_ADDR_LEN))RET(EINVAL);
	if((r=mutex_lock(&dev->lifecycle_lock))!=0)return SETERR(r);
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	registered=dev->registered;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	if(registered&&(r=netdev_callback_begin(dev))!=0)goto out;
	blocked=registered;
	dev_flags = spinlock_lock_irqsave(&dev->lock);
	changed = dev->addr_len != length ||
		  (length && memcmp(dev->dev_addr, address, length));
	spinlock_unlock_irqrestore(&dev->lock, dev_flags);
	if (blocked && changed)
		netdev_tx_queue_purge(dev);
	if(registered&&dev->ops->set_mac_address)r=dev->ops->set_mac_address(dev,address,length);
	if(r)goto done;
	dev_flags=spinlock_lock_irqsave(&dev->lock);
	memzero(dev->dev_addr,sizeof(dev->dev_addr));
	if(length)memcpy(dev->dev_addr,address,length);
	dev->addr_len=(uint8_t)length;
	spinlock_unlock_irqrestore(&dev->lock,dev_flags);
	done:
	if(blocked)netdev_callback_end(dev);
	out:
	mutex_unlock(&dev->lifecycle_lock);
	if(r)return SETERR(r);
	if(registered&&changed){
		netdev_notify_changed(dev);
		netdev_event_raise(dev,NETDEV_EVENT_MAC,"link");
	}
	return 0;
}
