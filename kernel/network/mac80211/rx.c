/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/net/ethernet.h>
#include<kernel/core/log.h>
#include"ieee80211_i.h"

static bool rx_multicast(struct sk_buff*skb){
	unsigned offset=IEEE80211_SKB_RXCB(skb)->flag&IEEE80211_RX_8023?0:4;
	return skb->len>offset&&(skb->data[offset]&1);
}

static unsigned rx_protocol(struct sk_buff*skb){
	unsigned flags=IEEE80211_SKB_RXCB(skb)->flag,offset=12;
	if(!(flags&IEEE80211_RX_8023)){
		if(skb->len<24)return 0;
		unsigned fc=ieee80211_get_le16(skb->data),type=fc&0xfc;
		if((type!=8&&type!=0x88)||(fc&0x8000)||((fc&0x4000)&&!(flags&IEEE80211_RX_IV_STRIPPED)))return 0;
		offset=type==0x88?32:30;
		if(skb->len<offset+2||memcmp(skb->data+offset-6,"\xaa\xaa\3\0\0\0",6))return 0;
	}
	return skb->len>=offset+2?skb->data[offset]<<8|skb->data[offset+1]:0;
}

static void rx_note(struct ieee80211_local*l,struct sk_buff*skb,
	enum ieee80211_rx_result result,unsigned length,unsigned fc,bool multicast,unsigned protocol,int error){
	static const char*const names[]={
		"MAC accepted","control","state","frequency","DS","BSSID","destination","fragment",
		"QoS","type","key index","decrypt","duplicate","LLC/SNAP","length","replay",
		"unauthorized","plaintext","stopped","version","queue full","Ethernet",
		"Michael MIC",
	};
	if(result>=IEEE80211_RX_RESULT_COUNT)return;
	__atomic_add_fetch(&l->rx_results[result],1,__ATOMIC_RELAXED);
	const struct ieee80211_rx_status*status=IEEE80211_SKB_RXCB(skb);
	if(!(status->flag&IEEE80211_RX_DECRYPTED))return;
	unsigned kind=protocol==0x806?0:protocol==0x800?1:2;
	unsigned*counter=&l->rx_logged[multicast][kind];
	unsigned logged=__atomic_load_n(counter,__ATOMIC_RELAXED);
	do{
		if(logged>=16)return;
	}while(!__atomic_compare_exchange_n(counter,&logged,logged+1,false,
		__ATOMIC_RELAXED,__ATOMIC_RELAXED));
	const struct ieee80211_key*key=NULL;
	if(result==IEEE80211_RX_REPLAY&&status->keyidx<=3&&status->tid<=16&&skb->len>=14)
		key=&l->keys[skb->data[0]&1?1+status->keyidx:0];
	log_debug("mac80211 RX %s: status %d protocol %#x in/out %u/%u fc %#x freq %u/%u state %u auth %u flags %#x key %u tid %u PN %llu minimum %llu valid/offload %u/%u",
		  names[result], error, protocol, length, skb->len, fc,
		  status->freq, l->wdev.bss.freq, l->wdev.state,
		  l->wdev.authorized, status->flag, status->keyidx,
		  status->tid, (unsigned long long)status->pn,
		  (unsigned long long)(key ? key->hw_rx_pn[status->tid] : 0),
		  key && key->valid, key && key->offloaded);
}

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
		enum ieee80211_rx_result result=l->accepting?IEEE80211_RX_QUEUE_FULL:IEEE80211_RX_STOPPED;
		spinlock_unlock_irqrestore(&l->rx_queue.lock,flags);
		rx_note(l,skb,result,skb->len,skb->len>=2?ieee80211_get_le16(skb->data):0,rx_multicast(skb),rx_protocol(skb),0);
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

/* Counts a group frame that failed Michael unless its TSC is a replay; never delivers it. */
static enum ieee80211_rx_result ieee80211_rx_mic_failure(struct ieee80211_local*l,
	const struct ieee80211_hdr*h,const struct ieee80211_rx_status*status){
	if(!(h->addr1[0]&1)||!(status->flag&IEEE80211_RX_DECRYPTED)||
		status->keyidx<1||status->keyidx>3||status->tid>16)
		return IEEE80211_RX_MIC_FAILURE;
	struct ieee80211_key*key=&l->keys[1+status->keyidx];
	/* Like Linux, a failure the hardware found before the key was installed still counts. */
	if(key->valid&&key->offloaded&&key->conf.cipher==WLAN_CIPHER_SUITE_TKIP){
		if(!(status->flag&IEEE80211_RX_PN_VALID)||status->pn>>48||
			status->pn<=key->hw_rx_pn[status->tid])
			return IEEE80211_RX_MIC_FAILURE;
		/*
		 * Unlike Linux, the TSC advances here so a replay is not counted twice. Michael
		 * is only checked after the ICV passed under this TSC's key, so the AP already
		 * used this TSC and moving past it skips none of its later frames.
		 */
		key->hw_rx_pn[status->tid]=status->pn;
	}
	cfg80211_michael_mic_failure(&l->wdev,h->addr2,status->keyidx,status->pn);
	return IEEE80211_RX_MIC_FAILURE;
}

static enum ieee80211_rx_result ieee80211_rx_data(struct ieee80211_local*l,struct sk_buff*skb){
	static const uint8_t snap[]={0xaa,0xaa,3,0,0,0};
	struct ieee80211_rx_status*status=IEEE80211_SKB_RXCB(skb);
	struct wireless_dev*d=&l->wdev;
	bool encrypted=status->flag&IEEE80211_RX_DECRYPTED;
	unsigned validated=IEEE80211_RX_IV_STRIPPED|IEEE80211_RX_PN_VALIDATED;
	struct ieee80211_key*rx_key=NULL;
	if(d->state!=CFG80211_ASSOCIATED)return IEEE80211_RX_STATE;
	if(status->freq!=d->bss.freq)return IEEE80211_RX_FREQ;
	if((status->flag&IEEE80211_RX_MMIC_ERROR)&&(status->flag&IEEE80211_RX_8023))
		return IEEE80211_RX_MIC_FAILURE;
	if(!(status->flag&IEEE80211_RX_8023)){
		struct ieee80211_hdr*h=(void*)skb->data;
		uint16_t fc=le16toh(h->frame_control),seq=le16toh(h->seq_ctrl);
		size_t hdrlen=24;
		if((fc&0x0300)!=IEEE80211_FCTL_FROMDS)return IEEE80211_RX_DS;
		if(memcmp(h->addr2,l->vif.bssid,6))return IEEE80211_RX_BSSID;
		if(!(h->addr1[0]&1)&&memcmp(h->addr1,l->vif.addr,6))return IEEE80211_RX_DEST;
		if((fc&IEEE80211_FCTL_MOREFRAGS)||(seq&15))return IEEE80211_RX_FRAGMENT;
		if((fc&0x00fc)==0x88){
			if(skb->len<26||(skb->data[24]&0x80)||(fc&0x8000))return IEEE80211_RX_QOS;
			hdrlen=26;
		}else if((fc&0x00fc)!=IEEE80211_FTYPE_DATA)return IEEE80211_RX_TYPE;
		if(status->flag&IEEE80211_RX_MMIC_ERROR)
			return ieee80211_rx_mic_failure(l,h,status);
		if(encrypted&&(status->flag&validated)!=validated){
			if(status->keyidx>3)return IEEE80211_RX_KEY;
			rx_key=&l->keys[h->addr1[0]&1?1+status->keyidx:0];
		}
		if((fc&IEEE80211_FCTL_PROTECTED)&&!encrypted){
			if(skb->len<32)return IEEE80211_RX_LENGTH;
			unsigned index=(h->addr1[0]&1)?1+(skb->data[27]>>6):0;
			if(ieee80211_ccmp_decrypt(&l->keys[index],skb))return IEEE80211_RX_DECRYPT;
			encrypted=true;
		}
		if((fc&IEEE80211_FCTL_RETRY)&&l->rx_sequence_valid&&seq==l->rx_sequence)return IEEE80211_RX_DUPLICATE;
		if(skb->len<hdrlen+8||memcmp(skb->data+hdrlen,snap,6))return IEEE80211_RX_SNAP;
		uint8_t addresses[12];
		memcpy(addresses,h->addr1,6);
		memcpy(addresses+6,h->addr3,6);
		skb_pull(skb,hdrlen+6-12);
		memcpy(skb->data,addresses,12);
		l->rx_sequence=seq;
		l->rx_sequence_valid=true;
	}
	if(skb->len<14||skb->len>1514)return IEEE80211_RX_LENGTH;
	if(rx_key&&!ieee80211_rx_replay(rx_key,status))return IEEE80211_RX_REPLAY;
	bool eapol=skb->data[12]==0x88&&skb->data[13]==0x8e;
	if(eapol){
		if(!memcmp(skb->data+6,l->vif.bssid,6))cfg80211_rx_control_port(d,skb->data,skb->len);
		return IEEE80211_RX_CONTROL;
	}
	if(!d->authorized)return IEEE80211_RX_UNAUTHORIZED;
	return d->privacy&&!encrypted?IEEE80211_RX_PLAINTEXT:IEEE80211_RX_DELIVER;
}

void ieee80211_rx_work(work_struct*work){
	struct ieee80211_local*l=container_of(work,struct ieee80211_local,rx_work);
	struct sk_buff*skb;
	while((skb=skb_dequeue(&l->rx_queue))){
		enum ieee80211_rx_result result=IEEE80211_RX_RESULT_COUNT;
		unsigned length=skb->len,fc=skb->len>=2?ieee80211_get_le16(skb->data):0,protocol=rx_protocol(skb);
		bool multicast=rx_multicast(skb);
		mutex_lock_uninterruptible(&l->hw.wiphy->lock);
		if(!l->started||l->hw.wiphy->closing){result=IEEE80211_RX_STOPPED;goto next;}
		if(IEEE80211_SKB_RXCB(skb)->flag&IEEE80211_RX_8023)result=ieee80211_rx_data(l,skb);
		else if(skb->len>=24){
			uint16_t fc=ieee80211_get_le16(skb->data);
			if(fc&3){result=IEEE80211_RX_VERSION;goto next;}
			if((fc&0x000c)==IEEE80211_FTYPE_MGMT){
				if(!(fc&(0x0300|IEEE80211_FCTL_MOREFRAGS))&&!(ieee80211_get_le16(skb->data+22)&15)&&
					ieee80211_rx_pmf(l,skb))ieee80211_rx_mgmt_frame(l,skb);
			}else if((fc&0x000c)==IEEE80211_FTYPE_DATA)result=ieee80211_rx_data(l,skb);
		}else result=IEEE80211_RX_LENGTH;
next:
		rx_note(l,skb,result,length,fc,multicast,protocol,0);
		mutex_unlock(&l->hw.wiphy->lock);
		if(result==IEEE80211_RX_DELIVER){
			int error=ethernet_receive(l->wdev.netdev,skb->data,skb->len);
			if(error)rx_note(l,skb,IEEE80211_RX_ETHERNET,length,fc,multicast,protocol,error);
		}
		kfree_skb(skb);
	}
}
