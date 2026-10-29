/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/net/ethernet.h>
#include"ieee80211_i.h"

static bool ieee80211_rx_pmf(struct ieee80211_local*l,struct sk_buff*skb){
	uint16_t fc=ieee80211_get_le16(skb->data),type=fc&0x00fc;
	bool protected=!!(fc&IEEE80211_FCTL_PROTECTED);
	if(type==IEEE80211_STYPE_BEACON&&l->wdev.authorized){
		if(l->keys[7].valid||l->keys[8].valid){
			if(protected||memcmp(skb->data+10,l->vif.bssid,6)||memcmp(skb->data+16,l->vif.bssid,6))return false;
			if(skb->len<54)return false;
			unsigned index=ieee80211_get_le16(skb->data+skb->len-16);
			return index>=6&&index<=7&&!ieee80211_bip_verify(&l->keys[index+1],skb);
		}
	}
	if(!l->wdev.mfp||!l->wdev.authorized)return !protected;
	if(memcmp(skb->data+10,l->vif.bssid,6)||memcmp(skb->data+16,l->vif.bssid,6))return false;
	bool multicast=!!(skb->data[4]&1);
	if(!multicast&&memcmp(skb->data+4,l->vif.addr,6))return false;
	bool robust=type==IEEE80211_STYPE_DEAUTH||type==IEEE80211_STYPE_DISASSOC||type==0x00d0;
	if(!robust)return !protected;
	if(type==0x00d0&&!protected&&skb->len>24&&skb->data[24]==4)return true;
	if(multicast){
		if(protected||skb->len<44)return false;
		unsigned index=ieee80211_get_le16(skb->data+skb->len-16);
		if(index<4||index>5||ieee80211_bip_verify(&l->keys[index+1],skb))return false;
	}else if(!protected||ieee80211_ccmp_decrypt(&l->keys[0],skb))return false;
	ieee80211_put_le16(skb->data,fc&~IEEE80211_FCTL_PROTECTED);
	return true;
}

void ieee80211_rx_irqsafe(struct ieee80211_hw*hw,struct sk_buff*skb){
	struct ieee80211_local*l=hw_to_local(hw);
	uintn_t flags=spinlock_lock_irqsave(&l->rx_queue.lock);
	if(!l->accepting||l->rx_queue.qlen>=256){
		spinlock_unlock_irqrestore(&l->rx_queue.lock,flags);
		kfree_skb(skb);
		return;
	}
	__skb_queue_tail(&l->rx_queue,skb);
	queue_work(l->workqueue,&l->rx_work);
	spinlock_unlock_irqrestore(&l->rx_queue.lock,flags);
}

bool ieee80211_rx_replay(struct ieee80211_key*key,const struct ieee80211_rx_status*status){
	if(!key||!status||!key->valid||!key->offloaded||
		!(status->flag&IEEE80211_RX_PN_VALID)||status->tid>16||status->pn>>48||
		status->pn<=key->hw_rx_pn[status->tid])return false;
	key->hw_rx_pn[status->tid]=status->pn;
	return true;
}

static bool ieee80211_rx_data(struct ieee80211_local*l,struct sk_buff*skb){
	static const uint8_t snap[]={0xaa,0xaa,3,0,0,0};
	struct ieee80211_rx_status*status=IEEE80211_SKB_RXCB(skb);
	struct wireless_dev*d=&l->wdev;
	bool encrypted=status->flag&IEEE80211_RX_DECRYPTED;
	struct ieee80211_key*rx_key=NULL;
	if(d->state!=CFG80211_ASSOCIATED||status->freq!=d->bss.freq)return false;
	if(!(status->flag&IEEE80211_RX_8023)){
		struct ieee80211_hdr*h=(void*)skb->data;
		uint16_t fc=le16toh(h->frame_control),seq=le16toh(h->seq_ctrl);
		size_t hdrlen=24;
			if((fc&0x0300)!=IEEE80211_FCTL_FROMDS||memcmp(h->addr2,l->vif.bssid,6)||
				(!(h->addr1[0]&1)&&memcmp(h->addr1,l->vif.addr,6))||
				(fc&IEEE80211_FCTL_MOREFRAGS)||(seq&15))return false;
		if((fc&0x00fc)==0x88){
			if(skb->len<26||(skb->data[24]&0x80)||(fc&0x8000))return false;
			hdrlen=26;
		}else if((fc&0x00fc)!=IEEE80211_FTYPE_DATA)return false;
		if(encrypted){
			if(status->keyidx>3)return false;
			rx_key=&l->keys[h->addr1[0]&1?1+status->keyidx:0];
		}
		if((fc&IEEE80211_FCTL_PROTECTED)&&!encrypted){
			if(skb->len<32)return false;
			unsigned index=(h->addr1[0]&1)?1+(skb->data[27]>>6):0;
			if(ieee80211_ccmp_decrypt(&l->keys[index],skb))return false;
			encrypted=true;
		}
		if((fc&IEEE80211_FCTL_RETRY)&&l->rx_sequence_valid&&seq==l->rx_sequence)return false;
		if(skb->len<hdrlen+8||memcmp(skb->data+hdrlen,snap,6))return false;
		uint8_t addresses[12];
		memcpy(addresses,h->addr1,6);
		memcpy(addresses+6,h->addr3,6);
		skb_pull(skb,hdrlen+6-12);
		memcpy(skb->data,addresses,12);
		l->rx_sequence=seq;
		l->rx_sequence_valid=true;
	}
	if(skb->len<14||skb->len>1514)return false;
	if(rx_key&&!ieee80211_rx_replay(rx_key,status))return false;
	bool eapol=skb->data[12]==0x88&&skb->data[13]==0x8e;
	if(eapol){
		if(!memcmp(skb->data+6,l->vif.bssid,6))cfg80211_rx_control_port(d,skb->data,skb->len);
		return false;
	}
	return d->authorized&&(!d->privacy||encrypted);
}

void ieee80211_rx_work(work_struct*work){
	struct ieee80211_local*l=container_of(work,struct ieee80211_local,rx_work);
	struct sk_buff*skb;
	while((skb=skb_dequeue(&l->rx_queue))){
		bool deliver=false;
		mutex_lock_uninterruptible(&l->hw.wiphy->lock);
		if(!l->started||l->hw.wiphy->closing)goto next;
		if(IEEE80211_SKB_RXCB(skb)->flag&IEEE80211_RX_8023)deliver=ieee80211_rx_data(l,skb);
		else if(skb->len>=24){
			uint16_t fc=ieee80211_get_le16(skb->data);
			if(fc&3)goto next;
			if((fc&0x000c)==IEEE80211_FTYPE_MGMT){
				if(!(fc&(0x0300|IEEE80211_FCTL_MOREFRAGS))&&!(ieee80211_get_le16(skb->data+22)&15)&&
					ieee80211_rx_pmf(l,skb))ieee80211_rx_mgmt_frame(l,skb);
			}else if((fc&0x000c)==IEEE80211_FTYPE_DATA)deliver=ieee80211_rx_data(l,skb);
		}
next:
		mutex_unlock(&l->hw.wiphy->lock);
		if(deliver)ethernet_receive(l->wdev.netdev,skb->data,skb->len);
		kfree_skb(skb);
	}
}
