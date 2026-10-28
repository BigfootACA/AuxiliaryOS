/* SPDX-License-Identifier: GPL-2.0-only */
#include"ieee80211_i.h"

int ieee80211_tx_ethernet(struct ieee80211_local*l,const uint8_t*data,size_t len,bool control,bool unencrypted){
	static const uint8_t snap[]={0xaa,0xaa,3,0,0,0};
	struct sk_buff*skb;
	struct wireless_dev*d=&l->wdev;
	if(l->hw.wiphy->reg_pending)return EBUSY;
	if(len<14||len>1514||memcmp(data+6,l->vif.addr,6))return EINVAL;
	bool eapol=data[12]==0x88&&data[13]==0x8e;
	if(control!=eapol)return EACCES;
	if(unencrypted&&!control)return EINVAL;
	if(d->state!=CFG80211_ASSOCIATED||!l->started)return ENOTCONN;
	if(!control&&!d->authorized)return EACCES;
	if(control&&memcmp(data,l->vif.bssid,6))return EINVAL;
	if(d->privacy&&!control&&!l->keys[0].valid)return ENOKEY;
	if(l->hw.tx_encap_offload){
		if(!(skb=alloc_skb(len,GFP_KERNEL)))return ENOMEM;
		skb_put_data(skb,data,len);
	}else{
		if(!(skb=ieee80211_mgmt_frame(l,IEEE80211_FTYPE_DATA|IEEE80211_FCTL_TODS,l->vif.bssid,data,len-14+8)))return ENOMEM;
		memcpy(skb->data+24,snap,6);
		memcpy(skb->data+30,data+12,len-12);
		if(d->privacy&&l->keys[0].valid&&!unencrypted){
			if(l->keys[0].offloaded)
				ieee80211_put_le16(skb->data,ieee80211_get_le16(skb->data)|IEEE80211_FCTL_PROTECTED);
			else{
				int r=ieee80211_ccmp_encrypt(&l->keys[0],skb);
				if(r){kfree_skb(skb);return r;}
			}
		}
	}
	return l->ops->tx(&l->hw,&l->vif,skb);
}

int ieee80211_subif_start_xmit(net_device*dev,const void*data,size_t len){
	struct ieee80211_local*l=dev->private;
	mutex_lock_uninterruptible(&l->hw.wiphy->lock);
	int r=ieee80211_tx_ethernet(l,data,len,false,false);
	mutex_unlock(&l->hw.wiphy->lock);
	return r;
}
