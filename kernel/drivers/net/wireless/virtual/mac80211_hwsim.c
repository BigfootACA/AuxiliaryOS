/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/net/mac80211_hwsim.h>
#include<kernel/core/driver.h>
#include<kernel/radio/rfkill.h>

struct hwsim_radio{
	struct hwsim_radio*next;
	struct ieee80211_hw*hw;
	uint32_t freq;
	bool enabled;
	hwsim_receive_fn receive;
	void*priv;
	struct sk_buff_head rx;
	work_struct work;
	struct rfkill rfkill;
	struct device device;
	bool blocked;
};

static spinlock hwsim_lock=spinlock_initiator;
static struct hwsim_radio*radios;
static const struct ieee80211_channel hwsim_channels[]={
	{.center_freq=2412,.max_power=20},
	{.center_freq=2437,.max_power=20},
	{.center_freq=2462,.max_power=20},
	{.center_freq=2484,.flags=IEEE80211_CHAN_NO_IR,.max_power=20},
};

static int hwsim_rfkill_set_block(rfkill*rfk,bool blocked){
	struct hwsim_radio*r=rfk?rfk->private:NULL;
	uintn_t flags;
	if(!r)return EINVAL;
	flags=spinlock_lock_irqsave(&hwsim_lock);
	r->blocked=blocked;
	if(blocked)r->enabled=false;
	else if(r->hw&&r->hw->wiphy&&r->hw->wiphy->wdev&&
		r->hw->wiphy->wdev->netdev&&
		(r->hw->wiphy->wdev->netdev->flags&NETDEV_F_UP))
		r->enabled=true;
	spinlock_unlock_irqrestore(&hwsim_lock,flags);
	return 0;
}

static const rfkill_ops hwsim_rfkill_ops={
	.set_block=hwsim_rfkill_set_block,
};

static void hwsim_receive(work_struct*work){
	struct hwsim_radio*r=container_of(work,struct hwsim_radio,work);
	struct sk_buff*skb;
	while((skb=skb_dequeue(&r->rx)))r->receive(r->priv,skb);
}

static void hwsim_add(struct hwsim_radio*r){
	uintn_t flags=spinlock_lock_irqsave(&hwsim_lock);
	r->next=radios;
	radios=r;
	spinlock_unlock_irqrestore(&hwsim_lock,flags);
}

static void hwsim_remove(struct hwsim_radio*r){
	struct hwsim_radio**at;
	uintn_t flags=spinlock_lock_irqsave(&hwsim_lock);
	for(at=&radios;*at&&*at!=r;at=&(*at)->next);
	if(*at)*at=r->next;
	r->enabled=false;
	spinlock_unlock_irqrestore(&hwsim_lock,flags);
}

int mac80211_hwsim_xmit(struct hwsim_radio*sender,struct sk_buff*skb){
	int ret=0;
	uintn_t flags=spinlock_lock_irqsave(&hwsim_lock);
	if(!sender->enabled){ret=ENETDOWN;goto out;}
	if(skb->len<24||skb->len>2352){ret=EMSGSIZE;goto out;}
	for(struct hwsim_radio*r=radios;r;r=r->next){
		if(r==sender||!r->enabled||r->freq!=sender->freq)continue;
		struct sk_buff*copy=skb_copy(skb,GFP_ATOMIC);
		if(!copy)continue;
		memset(copy->cb,0,sizeof(copy->cb));
		*IEEE80211_SKB_RXCB(copy)=(struct ieee80211_rx_status){.freq=r->freq,.signal=-3000};
			if(r->hw)ieee80211_rx_irqsafe(r->hw,copy);
		else{
			spinlock_lock(&r->rx.lock);
			if(r->rx.qlen>=256)kfree_skb(copy);
			else{__skb_queue_tail(&r->rx,copy);schedule_work(&r->work);}
			spinlock_unlock(&r->rx.lock);
		}
	}
out:
	spinlock_unlock_irqrestore(&hwsim_lock,flags);
	kfree_skb(skb);
	return ret;
}

static int hwsim_start(struct ieee80211_hw*hw){
	struct hwsim_radio*r=hw->priv;
	uintn_t flags=spinlock_lock_irqsave(&hwsim_lock);
	if(r->blocked){
		spinlock_unlock_irqrestore(&hwsim_lock,flags);
		return EACCES;
	}
	r->enabled=true;
	spinlock_unlock_irqrestore(&hwsim_lock,flags);
	return 0;
}

static void hwsim_stop(struct ieee80211_hw*hw){
	struct hwsim_radio*r=hw->priv;
	uintn_t flags=spinlock_lock_irqsave(&hwsim_lock);
	r->enabled=false;
	spinlock_unlock_irqrestore(&hwsim_lock,flags);
}

static int hwsim_config(struct ieee80211_hw*hw,uint32_t freq){
	struct hwsim_radio*r=hw->priv;
	uintn_t flags=spinlock_lock_irqsave(&hwsim_lock);
	r->freq=freq;
	spinlock_unlock_irqrestore(&hwsim_lock,flags);
	return 0;
}

static int hwsim_tx(struct ieee80211_hw*hw,struct ieee80211_vif*vif,struct sk_buff*skb){
	(void)vif;
	return mac80211_hwsim_xmit(hw->priv,skb);
}

static const struct ieee80211_ops hwsim_ops={
	.start=hwsim_start,.stop=hwsim_stop,.config=hwsim_config,.tx=hwsim_tx,
};

struct ieee80211_hw*mac80211_hwsim_create(const uint8_t addr[6]){
	struct ieee80211_hw*hw=ieee80211_alloc_hw(sizeof(struct hwsim_radio),&hwsim_ops);
	if(!hw)return NULL;
	struct hwsim_radio*r=hw->priv;
	r->hw=hw;
	hw->wiphy->channels=hwsim_channels;
	hw->wiphy->n_channels=sizeof(hwsim_channels)/sizeof(hwsim_channels[0]);
	memcpy(hw->wiphy->perm_addr,addr,6);
	hwsim_add(r);
	int ret=ieee80211_register_hw(hw);
	if(ret){hwsim_remove(r);ieee80211_free_hw(hw);errno=ret;return NULL;}
	strlcpy(r->device.id,hw->wiphy->wdev->netdev->name,
		sizeof(r->device.id));
	hw->wiphy->dev=&r->device;
	hw->wiphy->radio=&r->rfkill;
	r->rfkill=(rfkill){
		.name=r->device.id,.dev=&r->device,.type=RFKILL_TYPE_WLAN,
		.ops=&hwsim_rfkill_ops,.private=r,
	};
	if((ret=rfkill_register(&r->rfkill))){
		ieee80211_unregister_hw(hw);hwsim_remove(r);ieee80211_free_hw(hw);
		errno=ret;return NULL;
	}
	return hw;
}

int mac80211_hwsim_destroy(struct ieee80211_hw*hw){
	struct hwsim_radio *r;
	if(!hw)return 0;
	/* A selftest may temporarily replace wiphy->radio with its own object. */
	r = hw->priv;
	(void)rfkill_unregister(&r->rfkill);
	int ret=ieee80211_unregister_hw(hw);
	if(ret)return ret;
	hwsim_remove(hw->priv);
	ieee80211_free_hw(hw);
	return 0;
}

struct hwsim_radio*mac80211_hwsim_peer(uint32_t freq,hwsim_receive_fn receive,void*priv){
	if(!freq||!receive)return NULL;
	struct hwsim_radio*r=zalloc(sizeof(*r));
	if(!r)return NULL;
	r->freq=freq;
	r->receive=receive;
	r->priv=priv;
	r->enabled=true;
	skb_queue_head_init(&r->rx);
	INIT_WORK(&r->work,hwsim_receive);
	hwsim_add(r);
	return r;
}

void mac80211_hwsim_peer_destroy(struct hwsim_radio*r){
	if(!r)return;
	hwsim_remove(r);
	cancel_work_sync(&r->work);
	skb_queue_purge(&r->rx);
	free(r);
}
