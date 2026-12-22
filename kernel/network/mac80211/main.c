/* SPDX-License-Identifier: GPL-2.0-only */
#include"ieee80211_i.h"
#include<net/if_arp.h>
#include<kernel/time/timer.h>

static int ieee80211_open(net_device*dev){
	struct ieee80211_local*l=dev->private;
	int r;
	mutex_lock_uninterruptible(&l->hw.wiphy->lock);
	if(l->hw.wiphy->closing){r=ENODEV;goto out;}
	if((r=l->ops->start(&l->hw)))goto out;
	l->started=true;
	if(l->ops->add_interface&&(r=l->ops->add_interface(&l->hw,&l->vif))){
		l->ops->stop(&l->hw);
		l->started=false;
		goto out;
	}
	l->added=true;
out:
	mutex_unlock(&l->hw.wiphy->lock);
	return r;
}

static int ieee80211_stop(net_device*dev){
	struct ieee80211_local*l=dev->private;
	mutex_lock_uninterruptible(&l->hw.wiphy->lock);
	ieee80211_abort_scan(l->hw.wiphy);
	if(l->hw.wiphy->scanning){
		mutex_unlock(&l->hw.wiphy->lock);
		uint64_t deadline=timer_read_milliseconds()+5000;
		do{
			flush_delayed_work(&l->scan_work);
			mutex_lock_uninterruptible(&l->hw.wiphy->lock);
			bool scanning=l->hw.wiphy->scanning;
			mutex_unlock(&l->hw.wiphy->lock);
			if(!scanning||timer_read_milliseconds()>=deadline)break;
			task_msleep(1);
		}while(true);
		mutex_lock_uninterruptible(&l->hw.wiphy->lock);
	}
	if(l->hw.wiphy->scanning){
		uint64_t cookie=l->scan_cookie;
		uintn_t flags=spinlock_lock_irqsave(&l->scan_lock);
		l->scan_cancelled=true;
		l->scan_aborted=true;
		l->scan_complete=true;
		l->hw_scanning=false;
		l->scan_cookie=0;
		spinlock_unlock_irqrestore(&l->scan_lock,flags);
		cfg80211_scan_done(l->hw.wiphy,cookie,true);
	}
	ieee80211_mgd_deauth(l->hw.wiphy,&l->wdev,3);
	if(l->added&&l->ops->remove_interface)l->ops->remove_interface(&l->hw,&l->vif);
	l->added=false;
	if(l->started)l->ops->stop(&l->hw);
	l->started=false;
	mutex_unlock(&l->hw.wiphy->lock);
	return 0;
}

static const net_device_ops ieee80211_netdev_ops={
	.open=ieee80211_open,.stop=ieee80211_stop,.start_xmit=ieee80211_subif_start_xmit,
};

struct ieee80211_hw*ieee80211_alloc_hw(size_t priv_size,const struct ieee80211_ops*ops){
	struct ieee80211_local*l;
	if(!ops||!ops->start||!ops->stop||!ops->tx||!ops->config||
		(!!ops->hw_scan!=!!ops->cancel_hw_scan)||priv_size>SIZE_MAX-sizeof(*l))return NULL;
	if(!(l=zalloc(sizeof(*l)+priv_size)))return NULL;
	l->hw.priv=l+1;
	l->ops=ops;
	if(!(l->hw.wiphy=wiphy_new(&mac80211_config_ops,0))){free(l);return NULL;}
	l->hw.wiphy->priv=l;
	l->hw.wiphy->wdev=&l->wdev;
	l->wdev.wiphy=l->hw.wiphy;
	l->hw.wiphy->ciphers[0]=WLAN_CIPHER_SUITE_CCMP;
	l->hw.wiphy->ciphers[1]=WLAN_CIPHER_SUITE_AES_CMAC;
	l->hw.wiphy->n_ciphers=2;
	l->hw.wiphy->mfp=true;
	l->hw.wiphy->auth_types=(1U<<0)|(1U<<3);
	l->vif.wdev=&l->wdev;
	skb_queue_head_init(&l->rx_queue);
	spinlock_init(&l->scan_lock);
	INIT_WORK(&l->rx_work,ieee80211_rx_work);
	INIT_DELAYED_WORK(&l->scan_work,ieee80211_scan_work);
	INIT_DELAYED_WORK(&l->mlme_work,ieee80211_mlme_work);
	return &l->hw;
}

struct ieee80211_hw*wiphy_to_ieee80211_hw(struct wiphy*p){
	struct ieee80211_local*l=p->priv;
	return &l->hw;
}

int ieee80211_register_hw(struct ieee80211_hw*hw){
	struct ieee80211_local*l=hw_to_local(hw);
	int r;
	if(l->wdev.netdev)return EALREADY;
	if(!(l->workqueue=alloc_ordered_workqueue("mac80211",0)))return ENOMEM;
	if(hw->vif_data_size&&!(l->vif.drv_priv=zalloc(hw->vif_data_size))){r=ENOMEM;goto fail;}
	if(!(l->wdev.netdev=netdev_alloc(0,"wlan%d",&ieee80211_netdev_ops))){r=ENOMEM;goto fail;}
	net_device*dev=l->wdev.netdev;
	dev->private=l;
	dev->type=ARPHRD_ETHER;
	dev->wireless=true;
	dev->addr_len=6;
	dev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	memcpy(dev->dev_addr,hw->wiphy->perm_addr,6);
	memcpy(l->vif.addr,dev->dev_addr,6);
	if((r=netdev_register(dev)))goto fail;
	uintn_t flags=spinlock_lock_irqsave(&l->rx_queue.lock);
	l->accepting=true;
	spinlock_unlock_irqrestore(&l->rx_queue.lock,flags);
	if((r=netdev_set_up(dev,true)))goto fail;
	if((r=wiphy_register(hw->wiphy)))goto fail;
	return 0;
fail:
	ieee80211_unregister_hw(hw);
	return r;
}

int ieee80211_unregister_hw(struct ieee80211_hw*hw){
	struct ieee80211_local*l=hw_to_local(hw);
	int r;
	if(l->wdev.netdev&&l->wdev.netdev->registered){
		r=netdev_unregister(l->wdev.netdev);
		if(r)return r;
	}
	wiphy_unregister(hw->wiphy);
	uintn_t flags=spinlock_lock_irqsave(&l->rx_queue.lock);
	l->accepting=false;
	spinlock_unlock_irqrestore(&l->rx_queue.lock,flags);
	cancel_delayed_work_sync(&l->scan_work);
	cancel_delayed_work_sync(&l->mlme_work);
	cancel_work_sync(&l->rx_work);
	skb_queue_purge(&l->rx_queue);
	if(l->workqueue)destroy_workqueue(l->workqueue);
	l->workqueue=NULL;
	if(l->wdev.netdev)netdev_put(l->wdev.netdev);
	l->wdev.netdev=NULL;
	free(l->vif.drv_priv);
	l->vif.drv_priv=NULL;
	return 0;
}

void ieee80211_free_hw(struct ieee80211_hw*hw){
	if(!hw)return;
	struct ieee80211_local*l=hw_to_local(hw);
	if(l->wdev.netdev)return;
	wiphy_free(hw->wiphy);
	free(l);
}

void ieee80211_flush_queues(struct ieee80211_hw*hw){
	struct ieee80211_local*l=hw_to_local(hw);
	flush_delayed_work(&l->scan_work);
	flush_workqueue(l->workqueue);
}

int ieee80211_config_channel(struct ieee80211_local*l,uint32_t freq){
	const struct ieee80211_channel*c=ieee80211_get_channel(l->hw.wiphy,freq);
	if(!c||(c->flags&IEEE80211_CHAN_DISABLED))return EINVAL;
	int r=l->ops->config(&l->hw,freq);
	if(!r)l->freq=freq;
	return r;
}
