/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/time/timer.h>
#include"ieee80211_i.h"

#ifdef CONFIG_FULL_SELFTEST
static struct ieee80211_hw *held_scan;
static struct ieee80211_hw *held_hardware_scan;
static bool held_hardware_cancelled;

void ieee80211_test_hold_scan(struct ieee80211_hw *hw)
{
	__atomic_store_n(&held_scan, hw, __ATOMIC_RELEASE);
}

void ieee80211_test_hold_hardware_scan(struct ieee80211_hw *hw)
{
	__atomic_store_n(&held_hardware_cancelled, false, __ATOMIC_RELEASE);
	__atomic_store_n(&held_hardware_scan, hw, __ATOMIC_RELEASE);
}

bool ieee80211_test_hardware_scan_cancelled(void)
{
	return __atomic_load_n(&held_hardware_cancelled, __ATOMIC_ACQUIRE);
}
#endif

static int ieee80211_probe(struct ieee80211_local*l){
	static const uint8_t broadcast[]={255,255,255,255,255,255};
	static const uint8_t rates[]={1,8,0x82,0x84,0x8b,0x96,12,24,48,108};
	struct cfg80211_scan_request*req=&l->hw.wiphy->scan_req;
	struct sk_buff*skb=ieee80211_mgmt_frame(l,IEEE80211_STYPE_PROBE_REQ,broadcast,broadcast,2+req->ssid_len+sizeof(rates));
	if(!skb)return ENOMEM;
	uint8_t*body=skb->data+24;
	body[0]=0;
	body[1]=req->ssid_len;
	memcpy(body+2,req->ssid,req->ssid_len);
	memcpy(body+2+req->ssid_len,rates,sizeof(rates));
	return l->ops->tx(&l->hw,&l->vif,skb);
}

int ieee80211_scan(struct wiphy*p,struct cfg80211_scan_request*req){
	struct ieee80211_local*l=p->priv;
	if(!l->started)return ENETDOWN;
	if(l->stopping)return EBUSY;
	/* A refused request must not take over the state of the scan in flight. */
	uintn_t busy_flags=spinlock_lock_irqsave(&l->scan_lock);
	bool busy=l->hw_scanning;
	spinlock_unlock_irqrestore(&l->scan_lock,busy_flags);
	if(busy)return EBUSY;
	completion_reinit(&l->scan_done);
	l->scan_channel=0;
	l->scan_due=0;
	l->scan_cookie=req->cookie;
	bool hardware=l->ops->hw_scan!=NULL;
	#ifdef CONFIG_FULL_SELFTEST
	bool held=__atomic_load_n(&held_hardware_scan,__ATOMIC_ACQUIRE)==&l->hw;
	hardware|=held;
	#endif
	if(hardware){
		uintn_t flags=spinlock_lock_irqsave(&l->scan_lock);
		l->hw_scanning=true,l->scan_complete=l->scan_aborted=l->scan_cancelled=false;
		spinlock_unlock_irqrestore(&l->scan_lock,flags);
		int r=l->ops->hw_scan?l->ops->hw_scan(&l->hw,req):0;
		if(r){
			flags=spinlock_lock_irqsave(&l->scan_lock);
			l->hw_scanning=false;
			spinlock_unlock_irqrestore(&l->scan_lock,flags);
		}
		return r;
	}
	#ifdef CONFIG_FULL_SELFTEST
	if (__atomic_load_n(&held_scan, __ATOMIC_ACQUIRE) == &l->hw)
		return 0;
	#endif
	mod_delayed_work(l->workqueue,&l->scan_work,0);
	return 0;
}

void ieee80211_abort_scan(struct wiphy*p){
	struct ieee80211_local*l=p->priv;
	uintn_t flags=spinlock_lock_irqsave(&l->scan_lock);
	bool hardware=l->hw_scanning;
	bool cancel=hardware&&!l->scan_cancelled&&!l->scan_complete;
	if(hardware)l->scan_cancelled=l->scan_aborted=true;
	spinlock_unlock_irqrestore(&l->scan_lock,flags);
	if(hardware){
		if(cancel){
			#ifdef CONFIG_FULL_SELFTEST
			if(__atomic_load_n(&held_hardware_scan,__ATOMIC_ACQUIRE)==&l->hw)
				__atomic_store_n(&held_hardware_cancelled,true,__ATOMIC_RELEASE);
			else
			#endif
				l->ops->cancel_hw_scan(&l->hw);
		}
		return;
	}
	cancel_delayed_work(&l->scan_work);
	if(p->scanning)cfg80211_scan_done(p,l->scan_cookie,true);
}

void ieee80211_scan_completed(struct ieee80211_hw*hw,uint64_t cookie,bool aborted){
	struct ieee80211_local*l=hw_to_local(hw);
	uintn_t flags=spinlock_lock_irqsave(&l->scan_lock);
	if(l->hw_scanning&&l->scan_cookie==cookie&&!l->scan_complete){
		l->scan_complete=true,l->scan_aborted=aborted||l->scan_cancelled;
		mod_delayed_work(l->workqueue,&l->scan_work,0);
	}
	spinlock_unlock_irqrestore(&l->scan_lock,flags);
}

void ieee80211_scan_work(work_struct*work){
	struct ieee80211_local*l=container_of(to_delayed_work(work),struct ieee80211_local,scan_work);
	struct wiphy*p=l->hw.wiphy;
	uint64_t now=timer_read_milliseconds();
	bool aborted=false;
	mutex_lock_uninterruptible(&p->lock);
	if(!p->scanning)goto out;
	uintn_t flags=spinlock_lock_irqsave(&l->scan_lock);
	bool hardware=l->hw_scanning,complete=l->scan_complete;
	if(hardware&&complete)l->hw_scanning=false,aborted=l->scan_aborted;
	spinlock_unlock_irqrestore(&l->scan_lock,flags);
	if(hardware){if(complete)goto done;goto out;}
	if(p->closing||!l->started)goto out;
	if(now<l->scan_due){
		mod_delayed_work(l->workqueue,&l->scan_work,l->scan_due-now);
		goto out;
	}
	if(l->scan_channel==p->scan_req.n_channels)goto done;
	if(ieee80211_config_channel(l,p->scan_req.freqs[l->scan_channel++])){aborted=true;goto done;}
	const struct ieee80211_channel*ch=ieee80211_get_channel(p,p->scan_req.freqs[l->scan_channel-1]);
	bool active=p->scan_req.active&&ch&&!(ch->flags&(IEEE80211_CHAN_NO_IR|IEEE80211_CHAN_RADAR));
	if(active&&ieee80211_probe(l)){aborted=true;goto done;}
	unsigned dwell=active?30:120;
	l->scan_due=now+dwell;
	mod_delayed_work(l->workqueue,&l->scan_work,dwell);
	goto out;
done:
	cfg80211_scan_done(p,l->scan_cookie,aborted);
	complete_all(&l->scan_done);
out:
	mutex_unlock(&p->lock);
}
