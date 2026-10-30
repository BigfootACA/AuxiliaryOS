/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/time/timer.h>
#include"ieee80211_i.h"

struct sk_buff*ieee80211_mgmt_frame(struct ieee80211_local*l,uint16_t type,const uint8_t*dest,const uint8_t*bssid,size_t body_len){
	struct sk_buff*skb=alloc_skb(24+body_len+16,GFP_KERNEL);
	if(!skb)return NULL;
	struct ieee80211_hdr*h=skb_put_zero(skb,24+body_len);
	h->frame_control=htole16(type);
	h->seq_ctrl=htole16(l->sequence++<<4);
	memcpy(h->addr1,dest,6);
	memcpy(h->addr2,l->vif.addr,6);
	memcpy(h->addr3,bssid,6);
	return skb;
}

static void ieee80211_mgd_timer(struct ieee80211_local*l){
	l->mlme_deadline=timer_read_milliseconds()+1000;
	mod_delayed_work(l->workqueue,&l->mlme_work,1000);
}

int ieee80211_mgd_auth(struct wiphy*p,struct wireless_dev*d,struct cfg80211_auth_request*req){
	struct ieee80211_local*l=p->priv;
	struct sk_buff*skb;
	int r;
	if((req->auth_type!=0&&req->auth_type!=3)||(!req->auth_type&&req->auth_data_len)||
		(req->auth_type==3&&(!req->auth_data||req->auth_data_len<4||req->auth_data_len>410)))return EOPNOTSUPP;
	if((r=ieee80211_config_channel(l,req->bss->freq)))return r;
	memcpy(l->vif.bssid,d->bss.bssid,6);
	l->vif.wme=l->wmm_requested=false;
	memset(l->vif.tx_conf,0,sizeof(l->vif.tx_conf));
	size_t body_len=req->auth_type==3?2+req->auth_data_len:6;
	if(!(skb=ieee80211_mgmt_frame(l,IEEE80211_STYPE_AUTH,l->vif.bssid,l->vif.bssid,body_len)))return ENOMEM;
	if(l->ops->prepare_peer&&(r=l->ops->prepare_peer(&l->hw,&l->vif))){kfree_skb(skb);return r;}
	ieee80211_put_le16(skb->data+24,req->auth_type);
	if(req->auth_type==3)memcpy(skb->data+26,req->auth_data,req->auth_data_len);
	else ieee80211_put_le16(skb->data+26,1);
	if(!(r=l->ops->tx(&l->hw,&l->vif,skb)))ieee80211_mgd_timer(l);
	else if(l->ops->bss_info_changed)l->ops->bss_info_changed(&l->hw,&l->vif);
	return r;
}

int ieee80211_mgd_assoc(struct wiphy*p,struct wireless_dev*d,struct cfg80211_assoc_request*req){
	static const uint8_t rates2[]={1,8,0x82,0x84,0x8b,0x96,12,24,48,108};
	static const uint8_t rates5[]={1,8,0x8c,18,0x98,36,0xb0,72,96,108};
	const uint8_t*rates=d->bss.freq<2500?rates2:rates5;
	struct ieee80211_local*l=p->priv;
	struct sk_buff*skb;
	size_t ssid_len=d->bss.ssid_len;
	struct ieee80211_tx_queue_params params[IEEE80211_NUM_ACS];
	l->wmm_requested=l->ops->conf_tx&&ieee80211_wmm_params(d->bss.ies,d->bss.ie_len,params);
	int r;
	if(!(skb=ieee80211_mgmt_frame(l,IEEE80211_STYPE_ASSOC_REQ,l->vif.bssid,l->vif.bssid,
		4+2+ssid_len+sizeof(rates2)+req->ie_len+(l->wmm_requested?9:0))))return ENOMEM;
	uint8_t*body=skb->data+24;
	ieee80211_put_le16(body,1|(req->privacy?0x10:0));
	ieee80211_put_le16(body+2,10);
	body[4]=0;body[5]=ssid_len;
	memcpy(body+6,d->bss.ssid,ssid_len);
	memcpy(body+6+ssid_len,rates,sizeof(rates2));
	if(req->ie_len)memcpy(body+6+ssid_len+sizeof(rates2),req->ie,req->ie_len);
	if(l->wmm_requested)memcpy(body+6+ssid_len+sizeof(rates2)+req->ie_len,
		"\xdd\x07\x00\x50\xf2\x02\x00\x01\x00",9);
	if(!(r=l->ops->tx(&l->hw,&l->vif,skb)))ieee80211_mgd_timer(l);
	return r;
}

int ieee80211_mgd_deauth(struct wiphy*p,struct wireless_dev*d,uint16_t reason){
	struct ieee80211_local*l=p->priv;
	if(l->started&&!p->reg_pending&&d->state!=CFG80211_IDLE){
		struct sk_buff*skb=ieee80211_mgmt_frame(l,IEEE80211_STYPE_DEAUTH,l->vif.bssid,l->vif.bssid,2);
		if(skb){
			ieee80211_put_le16(skb->data+24,reason);
			if(d->mfp&&d->authorized&&ieee80211_ccmp_encrypt(&l->keys[0],skb))kfree_skb(skb);
			else l->ops->tx(&l->hw,&l->vif,skb);
		}
	}
	cancel_delayed_work(&l->mlme_work);
	l->mlme_deadline=0;
	l->vif.assoc=false;
	l->vif.wme=l->wmm_requested=false;
	l->rx_sequence_valid=false;
	ieee80211_clear_keys(l);
	if(l->ops->bss_info_changed)l->ops->bss_info_changed(&l->hw,&l->vif);
	cfg80211_disconnected(d,reason);
	return 0;
}

void ieee80211_mlme_work(work_struct*work){
	struct ieee80211_local*l=container_of(to_delayed_work(work),struct ieee80211_local,mlme_work);
	uint64_t now=timer_read_milliseconds();
	mutex_lock_uninterruptible(&l->hw.wiphy->lock);
	if(l->mlme_deadline&&!l->hw.wiphy->closing){
		if(now<l->mlme_deadline)mod_delayed_work(l->workqueue,&l->mlme_work,l->mlme_deadline-now);
		else{
			l->mlme_deadline=0;
			l->vif.assoc=false;
			if(l->ops->bss_info_changed)l->ops->bss_info_changed(&l->hw,&l->vif);
			cfg80211_mgmt_timeout(&l->wdev);
		}
	}
	mutex_unlock(&l->hw.wiphy->lock);
}

void ieee80211_rx_mgmt_frame(struct ieee80211_local*l,struct sk_buff*skb){
	struct ieee80211_hdr*h=(void*)skb->data;
	struct ieee80211_rx_status*status=IEEE80211_SKB_RXCB(skb);
	uint16_t type=le16toh(h->frame_control)&0x00fc;
	struct wireless_dev*d=&l->wdev;
	if(type==IEEE80211_STYPE_BEACON||type==IEEE80211_STYPE_PROBE_RESP){
		if(skb->len<36||memcmp(h->addr2,h->addr3,6))return;
		if(type==IEEE80211_STYPE_PROBE_RESP&&memcmp(h->addr1,l->vif.addr,6))return;
		if(l->vif.assoc&&l->vif.wme&&status->freq==d->bss.freq&&!memcmp(h->addr3,l->vif.bssid,6))
			(void)ieee80211_wmm_config(l,skb->data+36,skb->len-36);
		cfg80211_inform_bss(l->hw.wiphy,status->freq,status->signal,h->addr3,
			ieee80211_get_le16(skb->data+34),ieee80211_get_le16(skb->data+32),
			skb->data+36,skb->len-36);
		return;
	}
	if(d->state==CFG80211_IDLE||status->freq!=d->bss.freq||
		memcmp(h->addr2,l->vif.bssid,6)||memcmp(h->addr3,l->vif.bssid,6)||
		(memcmp(h->addr1,l->vif.addr,6)&&!(d->mfp&&d->authorized&&(h->addr1[0]&1))))return;
	if(type==IEEE80211_STYPE_AUTH){
		if(skb->len<30||d->state!=CFG80211_AUTHENTICATING||ieee80211_get_le16(skb->data+24)!=d->auth_type)return;
		unsigned transaction=ieee80211_get_le16(skb->data+26);
		if((!d->auth_type&&transaction!=2)||(d->auth_type==3&&transaction!=1&&transaction!=2))return;
		l->mlme_deadline=0;
		cancel_delayed_work(&l->mlme_work);
		if(ieee80211_get_le16(skb->data+28)&&l->ops->bss_info_changed)
			l->ops->bss_info_changed(&l->hw,&l->vif);
		cfg80211_rx_auth(d,skb->data,skb->len,ieee80211_get_le16(skb->data+28),!d->auth_type);
	}else if(type==IEEE80211_STYPE_ASSOC_RESP){
		if(skb->len<30||d->state!=CFG80211_ASSOCIATING||
			!cfg80211_valid_ies(skb->data+30,skb->len-30))return;
		uint16_t code=ieee80211_get_le16(skb->data+26),aid=ieee80211_get_le16(skb->data+28)&0x3fff;
		if(!code&&(!aid||aid>2007))return;
		l->mlme_deadline=0;
		cancel_delayed_work(&l->mlme_work);
		l->vif.aid=aid;
		l->vif.assoc=!code;
		l->vif.assoc_capability=code?0:ieee80211_get_le16(skb->data+24);
		l->vif.wme=false;
		l->rx_sequence_valid=false;
		int error=code?0:ieee80211_wmm_config(l,skb->data+30,skb->len-30);
		if(l->ops->bss_info_changed){
			int r=error?:l->ops->bss_info_changed(&l->hw,&l->vif);
			if(r&&!code){
				l->vif.assoc=false;
				l->vif.wme=false;
				l->ops->bss_info_changed(&l->hw,&l->vif);
				cfg80211_mgmt_timeout(d);
				return;
			}
		}
		cfg80211_rx_assoc_resp(d,skb->data,skb->len,code);
	}else if(type==IEEE80211_STYPE_DEAUTH||type==IEEE80211_STYPE_DISASSOC){
		if(skb->len<26)return;
		l->vif.assoc=false;
		l->vif.wme=l->wmm_requested=false;
		l->mlme_deadline=0;
		cancel_delayed_work(&l->mlme_work);
		ieee80211_clear_keys(l);
		if(l->ops->bss_info_changed)l->ops->bss_info_changed(&l->hw,&l->vif);
		cfg80211_disconnected(d,ieee80211_get_le16(skb->data+24));
	}else cfg80211_rx_mgmt(d,skb->data,skb->len);
}
