/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include"core.h"
#include<endian.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>

static struct ath10k_core*core(struct ieee80211_hw*hw){return *(struct ath10k_core**)hw->priv;}
static uint32_t get32(const void*p){uint32_t n;memcpy(&n,p,4);return le32toh(n);}

static void ath10k_scan_complete_work(work_struct*work){
	struct ath10k_core*ar=container_of(work,struct ath10k_core,scan_complete_work);
	uint64_t cookie=ar->scan_complete_cookie;
	bool aborted=ar->scan_complete_aborted;
	ar->scan_complete_cookie=0;
	if(cookie&&ar->hw)ieee80211_scan_completed(ar->hw,cookie,aborted);
}

/* The transport worker holds ar->io; notify mac80211 only after that worker yields. */
void ath10k_scan_complete_locked(struct ath10k_core*ar,bool aborted){
	uint64_t cookie=ar->scan_cookie;
	if(!cookie){ar->scan_active=false;return;}
	ar->scan_cookie=0,ar->scan_active=false,ar->htt.frequency=ar->frequency;
	if(ar->scan_complete_ready){
		ar->scan_complete_cookie=cookie,ar->scan_complete_aborted=aborted;
		queue_work(system_wq,&ar->scan_complete_work);
	}else if(ar->hw)ieee80211_scan_completed(ar->hw,cookie,aborted);
}

static int command(struct ath10k_core*ar,unsigned id,unsigned tag,const void*value,size_t size){
	uint8_t data[256];
	size_t used=0;
	int r=ath_tlv_put(data,sizeof(data),&used,tag,value,size);
	return r?:ath10k_wmi_command(&ar->wmi,id,data,used);
}

enum radio_wait{WAIT_VDEV,WAIT_PEER,WAIT_UNMAP,WAIT_COMMANDS};

static int wait_response(struct ath10k_core*ar,enum radio_wait wait){
	uint64_t end=timer_read_milliseconds()+3000;
	int r;
	do{
		r=ath10k_pump(ar,timer_read_milliseconds());
		if(r&&r!=EAGAIN)return r;
		if(wait==WAIT_VDEV&&ar->vdev_done)return ar->vdev_status?EREMOTEIO:0;
		if(wait==WAIT_PEER&&ar->htt.peer_state==ATH10K_PEER_MAPPED)return 0;
		if(wait==WAIT_UNMAP&&ar->htt.peer_state==ATH10K_PEER_NONE)return 0;
		if(wait==WAIT_COMMANDS&&skb_queue_empty(&ar->wmi.tx))return 0;
		task_msleep(2);
	}while(timer_read_milliseconds()<end);
	return ar->wmi.error=ETIMEDOUT;
}

static int retire_peer(struct ath10k_core*ar){
	int r;
	if(ar->htt.peer_state==ATH10K_PEER_NONE)return 0;
	if(ar->htt.peer_state==ATH10K_PEER_CREATING&&(r=wait_response(ar,WAIT_PEER)))return r;
	if(ar->htt.peer_state==ATH10K_PEER_MAPPED){
		struct{uint32_t id;uint8_t mac[8];}req={0};
		memcpy(req.mac,ar->htt.peer_address,6);
		if((r=command(ar,0x6002,98,&req,sizeof(req))))return r;
		ar->htt.peer_state=ATH10K_PEER_DELETING;
	}
	return wait_response(ar,WAIT_UNMAP);
}

static int start(struct ieee80211_hw*hw){
	struct ath10k_core*ar=core(hw);
	int r=ar->wmi.error;
	if(r)return r;
	mutex_lock_uninterruptible(&ar->io);
	if(ar->vdev_created){r=EBUSY;goto out;}
	struct{uint32_t id,type,subtype;uint8_t mac[8];}req={.type=htole32(2)};
	memcpy(req.mac,hw->wiphy->perm_addr,6);
	r=command(ar,0x5001,86,&req,sizeof(req));
	if(!r){
		ar->vdev_created=true;
		uint32_t param[]={0,htole32(44),0};
		r=command(ar,0x5008,95,param,sizeof(param));
	}
	if(r&&ar->vdev_created)ar->wmi.error=r;
out:
	mutex_unlock(&ar->io);
	return r;
}

static void stop_radio(struct ieee80211_hw*hw){
	struct ath10k_core*ar=core(hw);
	uint32_t id=0;
	int r=0;
	mutex_lock_uninterruptible(&ar->io);
	if(!ar->vdev_created)goto out;
	if((r=ar->wmi.error)||(r=retire_peer(ar)))goto out;
	if((r=command(ar,0x5007,94,&id,4)))goto out;
	ar->associated=false;
	if(ar->vdev_started){
		ar->vdev_done=false,ar->vdev_status=0;
		if((r=command(ar,0x5006,93,&id,4))||(r=wait_response(ar,WAIT_VDEV)))goto out;
		ar->vdev_started=false;
	}
	if((r=command(ar,0x5002,87,&id,4))||(r=wait_response(ar,WAIT_COMMANDS)))goto out;
	ar->vdev_created=false;
out:
	if(r)ar->wmi.error=r;
	mutex_unlock(&ar->io);
}

static int configure(struct ieee80211_hw*hw,uint32_t frequency){
	struct ath10k_core*ar=core(hw);
	const struct ieee80211_channel*ch=ieee80211_get_channel(hw->wiphy,frequency);
	int r;
	if(!ch||ch->flags&IEEE80211_CHAN_DISABLED)return EINVAL;
	mutex_lock_uninterruptible(&ar->io);
	if(!ar->vdev_created){r=ENETDOWN;goto out;}
	if(ar->vdev_started&&ar->frequency==frequency&&ar->pmf==hw->wiphy->wdev->mfp){r=0;goto out;}
	struct{
		uint32_t vdev,request,beacon,dtim,flags,ssid_len;
		uint8_t ssid[32];
		uint32_t rate,power,noa,disable_ack;
	}req={.beacon=htole32(100),.dtim=htole32(1),.flags=htole32(hw->wiphy->wdev->mfp?2:0)};
	struct cfg80211_bss*bss=&hw->wiphy->wdev->bss;
	if(bss->ssid_len){req.ssid_len=htole32(bss->ssid_len);memcpy(req.ssid,bss->ssid,bss->ssid_len);}
	uint32_t channel[]={htole32(frequency),htole32(frequency),0,
		htole32((frequency<3000?1:0)|((ch->flags&IEEE80211_CHAN_NO_IR)?BIT(7):0)),
		htole32((ch->max_power*2)<<8|(ch->max_power*2)<<16),htole32(ch->max_power*2<<8)};
	uint8_t data[128];
	size_t used=0;
	if((r=ath_tlv_put(data,sizeof(data),&used,88,&req,sizeof(req)))||
		(r=ath_tlv_put(data,sizeof(data),&used,80,channel,sizeof(channel)))||
		(r=ath_tlv_put(data,sizeof(data),&used,18,NULL,0)))goto out;
	ar->vdev_done=false,ar->vdev_status=0,ar->request=0;
	r=ath10k_wmi_command(&ar->wmi,ar->vdev_started?0x5004:0x5003,data,used);
	if(!r)r=wait_response(ar,WAIT_VDEV);
	if(!r){
		ar->vdev_started=true,ar->frequency=ar->htt.frequency=frequency;
		ar->pmf=hw->wiphy->wdev->mfp;
	}
out:
	mutex_unlock(&ar->io);
	return r;
}

static int add_interface(struct ieee80211_hw*hw,struct ieee80211_vif*vif){
	(void)vif;
	return configure(hw,hw->wiphy->channels[0].center_freq);
}

static int ensure_peer(struct ath10k_core*ar,const uint8_t*address){
	int r;
	if(!memcmp(ar->htt.peer_address,address,6)&&ar->htt.peer_state==ATH10K_PEER_MAPPED)return 0;
	if((r=retire_peer(ar)))return r;
	struct{uint32_t id;uint8_t mac[8];uint32_t type;}req={.type=htole32(1)};
	memcpy(req.mac,address,6);
	if((r=command(ar,0x6001,97,&req,sizeof(req))))return r;
	memcpy(ar->htt.peer_address,address,6),ar->htt.peer_state=ATH10K_PEER_CREATING;
	return wait_response(ar,WAIT_PEER);
}

static int transmit(struct ieee80211_hw*hw,struct ieee80211_vif*vif,struct sk_buff*skb){
	struct ath10k_core*ar=core(hw);
	int r=0;
	(void)vif;
	mutex_lock_uninterruptible(&ar->io);
	if(!ar->vdev_started||ar->wmi.error){r=ar->wmi.error?:ENETDOWN;goto fail;}
	if(skb->len>=24&&!(skb->data[0]&0x0c)&&!(skb->data[4]&1)&&
		((skb->data[0]&0xf0)==0xb0||(skb->data[0]&0xf0)==0)){
		if((r=ensure_peer(ar,skb->data+4)))goto fail;
	}
	r=ath10k_wmi_poll(&ar->wmi,timer_read_milliseconds());
	if(r&&r!=EAGAIN)goto fail;
	if(!skb_queue_empty(&ar->wmi.tx)){r=EAGAIN;goto fail;}
	r=ath10k_htt_transmit(&ar->htt,skb);
	mutex_unlock(&ar->io);
	return r;
fail:
	mutex_unlock(&ar->io);
	kfree_skb(skb);
	return r;
}

static int bss_changed(struct ieee80211_hw*hw,struct ieee80211_vif*vif){
	struct ath10k_core*ar=core(hw);
	int r=0;
	mutex_lock_uninterruptible(&ar->io);
	if(!vif->assoc){
		uint32_t id=0;
		if(ar->associated)r=command(ar,0x5007,94,&id,4);
		ar->associated=false;
		goto out;
	}
	if((r=ensure_peer(ar,vif->bssid)))goto out;
	struct{
		uint8_t mac[8];
		uint32_t vdev,new_assoc,aid,flags,caps,listen,ht,max_mpdu,density,rates,nss,vht,mode,ht_info[2],n_legacy,n_ht;
	}req={.new_assoc=htole32(1),.aid=htole32(vif->aid),.flags=htole32(1|(vif->wdev->mfp?0x08000000:0)),
		.caps=htole32(vif->wdev->bss.capability),.listen=htole32(10),.nss=htole32(1),
		.mode=htole32(ar->frequency<3000?1:0)};
	memcpy(req.mac,vif->bssid,6);
	static const uint8_t allowed[]={2,4,11,22,12,24,48,108};
	uint8_t rates[8]={0};
	unsigned n_rates=0;
	const struct cfg80211_bss*bss=&vif->wdev->bss;
	for(size_t at=0;at+2<=bss->ie_len;){
		unsigned id=bss->ies[at],n=bss->ies[at+1];
		if(n>bss->ie_len-at-2){r=EBADMSG;goto out;}
		if(id==1||id==50)for(unsigned i=0;i<n;i++){
			uint8_t rate=bss->ies[at+2+i]&127;
			for(unsigned j=0;j<ARRAY_SIZE(allowed);j++)if(rate==allowed[j]&&n_rates<sizeof(rates)){
				bool duplicate=false;
				for(unsigned k=0;k<n_rates;k++)if(rates[k]==rate)duplicate=true;
				if(!duplicate)rates[n_rates++]=rate;
			}
		}
		at+=2+n;
	}
	if(!n_rates){r=ENOTSUP;goto out;}
	req.n_legacy=htole32(n_rates);
	uint32_t vht[4]={0};
	uint8_t data[160];
	size_t used=0;
	if((r=ath_tlv_put(data,sizeof(data),&used,101,&req,sizeof(req)))||
		(r=ath_tlv_put(data,sizeof(data),&used,17,rates,(n_rates+3)&~3U))||
		(r=ath_tlv_put(data,sizeof(data),&used,17,NULL,0))||
		(r=ath_tlv_put(data,sizeof(data),&used,102,vht,sizeof(vht))))goto out;
	if((r=ath10k_wmi_command(&ar->wmi,0x6005,data,used)))goto out;
	struct{uint32_t id,aid;uint8_t mac[8];}up={.aid=htole32(vif->aid)};
	memcpy(up.mac,vif->bssid,6);
	if((r=command(ar,0x5005,92,&up,sizeof(up))))goto out;
	ar->associated=true;
out:
	if(r)ar->wmi.error=r;
	mutex_unlock(&ar->io);
	return r;
}

static int hardware_scan(struct ieee80211_hw*hw,struct cfg80211_scan_request*scan){
	struct ath10k_core*ar=core(hw);
	uint8_t data[512],bssid[8]={255,255,255,255,255,255};
	uint32_t channels[CFG80211_MAX_CHANNELS];
	size_t used=0;
	int r;
	if(!scan->n_channels||scan->n_channels>ARRAY_SIZE(channels)||scan->ssid_len>32)return EINVAL;
	for(size_t i=0;i<scan->n_channels;i++){
		const struct ieee80211_channel*ch=ieee80211_get_channel(hw->wiphy,scan->freqs[i]);
		if(!ch||ch->flags&IEEE80211_CHAN_DISABLED)return EINVAL;
		channels[i]=htole32(scan->freqs[i]);
	}
	struct{
		uint32_t id,request,vdev,priority,events,active,passive,min_rest,max_rest,repeat,spacing,idle,max_time,delay,flags;
		uint32_t burst,n_channels,n_bssids,n_ssids,ie_len,probes;
		uint8_t mac[8],mask[8];
	}req={.id=htole32(0xa000|(scan->cookie%4095+1)),.request=htole32(0xa001),.priority=htole32(1),
		.events=htole32(0x1ff),.active=htole32(40),.passive=htole32(120),.min_rest=htole32(50),
		.max_rest=htole32(500),.max_time=htole32(20000),.delay=htole32(5),
		.flags=htole32(0x3c|(scan->active?0:1)),.n_channels=htole32(scan->n_channels),
		.n_bssids=htole32(1),.n_ssids=htole32(1),.probes=htole32(3)};
	struct{uint32_t size;uint8_t value[32];}ssid={.size=htole32(scan->ssid_len)};
	memcpy(req.mac,hw->wiphy->perm_addr,6),memcpy(ssid.value,scan->ssid,scan->ssid_len);
	if((r=ath_tlv_put(data,sizeof(data),&used,77,&req,sizeof(req)))||
		(r=ath_tlv_put(data,sizeof(data),&used,16,channels,scan->n_channels*4))||
		(r=ath_tlv_put(data,sizeof(data),&used,19,&ssid,sizeof(ssid)))||
		(r=ath_tlv_put(data,sizeof(data),&used,19,bssid,sizeof(bssid)))||
		(r=ath_tlv_put(data,sizeof(data),&used,17,NULL,0)))return r;
	mutex_lock_uninterruptible(&ar->io);
	if(ar->scan_active||!ar->vdev_started){r=EBUSY;goto out;}
	ar->scan_cookie=scan->cookie,ar->scan_id=le32toh(req.id),ar->scan_active=true,ar->scan_cancelled=false;
	ar->scan_deadline=timer_read_milliseconds()+22000;
	r=ath10k_wmi_command(&ar->wmi,0x3001,data,used);
	if(r)ar->scan_active=false;
out:
	mutex_unlock(&ar->io);
	return r;
}

static void cancel_scan_locked(struct ath10k_core*ar){
	uint32_t req[]={htole32(0xa001),htole32(ar->scan_id),0,0};
	if(ar->scan_cancelled)return;
	ar->scan_cancelled=true;
	ar->scan_deadline=timer_read_milliseconds()+5000;
	int r=command(ar,0x3002,78,req,sizeof(req));
	if(r)ar->wmi.error=r;
}

static void cancel_hardware_scan(struct ieee80211_hw*hw){
	struct ath10k_core*ar=core(hw);
	mutex_lock_uninterruptible(&ar->io);
	if(ar->scan_active)cancel_scan_locked(ar);
	mutex_unlock(&ar->io);
}

void ath10k_radio_poll(struct ath10k_core*ar,uint64_t now){
	if(ar->scan_active&&now>=ar->scan_deadline){
		if(ar->scan_cancelled){
			dev_warn(ar->dev,"ath10k scan cancellation timed out; completing it aborted");
			ath10k_scan_complete_locked(ar,true);
		}else cancel_scan_locked(ar);
	}
}

void ath10k_radio_event(void*priv,unsigned id,const void*data,size_t len){
	struct ath10k_core*ar=priv;
	struct ath_tlv_iter iter={data,len};
	struct ath_tlv tlv;
	const uint8_t*header=NULL,*frame=NULL;
	size_t frame_size=0;
	int r;
	if(id!=0x3001&&id!=0x5001&&id!=0x5002&&id!=0x7001&&id!=0x7006)return;
	while(!(r=ath_tlv_next(&iter,&tlv))){
		if(id==0x3001&&tlv.tag==36){
			if(tlv.size<24){ar->wmi.error=EBADMSG;return;}
			if(!ar->scan_active||get32(tlv.data+16)!=ar->scan_id||get32(tlv.data+12)!=0xa001)continue;
			if(get32(tlv.data+20)){ar->wmi.error=EBADMSG;return;}
			uint32_t type=get32(tlv.data);
			if(type&BIT(3))ar->htt.frequency=get32(tlv.data+8);
			if(type&(BIT(2)|BIT(8)))ar->htt.frequency=ar->frequency;
			if(type&(BIT(1)|BIT(4)|BIT(6))){
				ath10k_scan_complete_locked(ar,
					ar->scan_cancelled||get32(tlv.data+4)||!(type&BIT(1)));
			}
		}else if(id==0x5001&&tlv.tag==40){
			if(tlv.size<16||get32(tlv.data)||get32(tlv.data+4)!=ar->request){ar->wmi.error=EBADMSG;return;}
			ar->vdev_status=get32(tlv.data+12),ar->vdev_done=true;
		}else if(id==0x5002&&tlv.tag==41){
			if(tlv.size<4||get32(tlv.data)){ar->wmi.error=EBADMSG;return;}
			ar->vdev_done=true;
		}else if(id==0x7006&&tlv.tag==423){
			if(tlv.size<8){ar->wmi.error=EBADMSG;return;}
			ath10k_htt_management_complete(&ar->htt,get32(tlv.data));
		}else if(id==0x7001){
			if(tlv.tag==44){if(header||tlv.size<40){ar->wmi.error=EBADMSG;return;}header=tlv.data;}
			if(tlv.tag==17){if(frame){ar->wmi.error=EBADMSG;return;}frame=tlv.data,frame_size=tlv.size;}
		}
	}
	if(r!=ENOENT){ar->wmi.error=r;return;}
	if(id!=0x7001||!ar->reported||!ar->hw)return;
	if(!header||!frame||get32(header+16)>frame_size||get32(header+16)<24){ar->wmi.error=EBADMSG;return;}
	unsigned channel=get32(header),frequency=channel;
	if(channel==14)frequency=2484;
	else if(channel<14)frequency=2407+channel*5;
	else if(channel<200)frequency=5000+channel*5;
	if(!ieee80211_get_channel(ar->hw->wiphy,frequency)||(get32(header+20)&1))return;
	struct sk_buff*skb=alloc_skb(get32(header+16),GFP_KERNEL);
	if(!skb)return;
	memcpy(skb_put(skb,get32(header+16)),frame,get32(header+16));
	*IEEE80211_SKB_RXCB(skb)=(struct ieee80211_rx_status){.freq=frequency,.signal=((int)get32(header+4)-95)*100};
	ieee80211_rx_irqsafe(ar->hw,skb);
}

static const struct ieee80211_ops radio_ops={
	.start=start,.stop=stop_radio,.add_interface=add_interface,.config=configure,.tx=transmit,.bss_info_changed=bss_changed,
	.hw_scan=hardware_scan,.cancel_hw_scan=cancel_hardware_scan,
};

static bool frequency_allowed(struct ath10k_core*ar,uint32_t frequency){
	unsigned count=of_count_u32(&ar->dev->of,"ieee80211-freq-limit");
	if((int)count<0)return true;
	if(!count||(count&1))return false;
	for(unsigned i=0;i<count;i+=2){
		uint32_t low,high;
		if(of_read_u32_index(&ar->dev->of,"ieee80211-freq-limit",i,&low)||
			of_read_u32_index(&ar->dev->of,"ieee80211-freq-limit",i+1,&high)||low>high)return false;
		if(frequency*1000>=low&&frequency*1000<=high)return true;
	}
	return false;
}

static int configure_channels(struct ath10k_core*ar){
	uint8_t channels[CFG80211_MAX_CHANNELS*28];
	size_t used=0,n=0;
	uint32_t count=htole32(ar->n_channels);
	int r;
	for(size_t i=0;i<ar->n_channels;i++){
		const struct ieee80211_channel*ch=&ar->channels[i];
		uint32_t power=ch->max_power*2;
		uint32_t channel[]={htole32(ch->center_freq),htole32(ch->center_freq),0,
			htole32((ch->center_freq<3000?1:0)|((ch->flags&IEEE80211_CHAN_NO_IR)?BIT(7):0)),
			htole32(power<<8|power<<16),htole32(power<<8)};
		if((r=ath_tlv_put(channels,sizeof(channels),&n,80,channel,sizeof(channel))))return r;
	}
	size_t capacity=12+n;
	uint8_t*data=malloc(capacity);
	if(!data)return ENOMEM;
	r=ath_tlv_put(data,capacity,&used,79,&count,4);
	if(!r)r=ath_tlv_put(data,capacity,&used,18,channels,n);
	if(!r)r=ath10k_wmi_command(&ar->wmi,0x3003,data,used);
	free(data);
	if(r)return r;
	/* World domain, no per-country CTL; BDF and the channel table bound power. */
	uint32_t domain[]={0,htole32(0x60),htole32(0x60),htole32(0x60),htole32(0xff),htole32(0xff)};
	if((r=command(ar,0x4001,81,domain,sizeof(domain))))return r;
	return wait_response(ar,WAIT_COMMANDS);
}

int ath10k_radio_register(struct ath10k_core*ar){
	int r;
	if(ar->wmi.state!=ATH10K_WMI_READY)return EAGAIN;
	ar->n_channels=0;
	uint32_t low=le32toh(ar->wmi.regulatory[5]),high=le32toh(ar->wmi.regulatory[6]);
	for(unsigned channel=1;channel<=11;channel++){
		uint32_t frequency=2407+channel*5;
		if(frequency<low||frequency>high||!frequency_allowed(ar,frequency))continue;
		ar->channels[ar->n_channels++]=(struct ieee80211_channel){.center_freq=frequency,.max_power=20};
	}
	low=le32toh(ar->wmi.regulatory[7]),high=le32toh(ar->wmi.regulatory[8]);
	for(unsigned channel=36;channel<=48;channel+=4){
		uint32_t frequency=5000+channel*5;
		if(frequency<low||frequency>high||!frequency_allowed(ar,frequency))continue;
		ar->channels[ar->n_channels++]=(struct ieee80211_channel){.center_freq=frequency,
			.flags=IEEE80211_CHAN_NO_IR,.max_power=20};
	}
	if(!ar->n_channels)return ENOTSUP;
	mutex_lock_uninterruptible(&ar->io);
	r=configure_channels(ar);
	mutex_unlock(&ar->io);
	if(r)return r;
	ar->hw=ieee80211_alloc_hw(sizeof(ar),&radio_ops);
	if(!ar->hw)return ENOMEM;
	INIT_WORK(&ar->scan_complete_work,ath10k_scan_complete_work);
	ar->scan_complete_ready=true;
	*(struct ath10k_core**)ar->hw->priv=ar;
	ar->hw->wiphy->channels=ar->channels,ar->hw->wiphy->n_channels=ar->n_channels;
	memcpy(ar->hw->wiphy->perm_addr,ar->wmi.address,6);
	r=ieee80211_register_hw(ar->hw);
	if(r){ar->scan_complete_ready=false;ieee80211_free_hw(ar->hw),ar->hw=NULL;return r;}
	mutex_lock_uninterruptible(&ar->io);
	ar->htt.hw=ar->hw,ar->reported=true;
	mutex_unlock(&ar->io);
	dev_info(ar->dev,"ath10k %s registered (%zu channels, software CCMP/PMF)",
		ar->hw->wiphy->wdev->netdev->name,ar->n_channels);
	return 0;
}

int ath10k_radio_unregister(struct ath10k_core*ar){
	if(!ar->hw)return 0;
	if(ar->scan_complete_ready){
		mutex_lock_uninterruptible(&ar->io);
		ar->scan_complete_ready=false;
		mutex_unlock(&ar->io);
		flush_work(&ar->scan_complete_work);
	}
	mutex_lock_uninterruptible(&ar->io);
	ar->htt.hw=NULL;
	mutex_unlock(&ar->io);
	int r=ieee80211_unregister_hw(ar->hw);
	if(r){
		mutex_lock_uninterruptible(&ar->io);
		ar->htt.hw=ar->hw;
		mutex_unlock(&ar->io);
		return r;
	}
	ar->reported=false;
	ieee80211_free_hw(ar->hw),ar->hw=NULL;
	return 0;
}
