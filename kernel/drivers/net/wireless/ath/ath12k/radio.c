/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/crypt/crypto.h>
#include<kernel/net/mac80211.h>
#include<kernel/time/timer.h>
#include"pci.h"
#include"transport.h"
#include"wmi-control.h"
#include"radio.h"
#include"dp.h"
#include"radio-internal.h"

static bool scan_trace;
REGISTER_CMDLINE(ath12k_scan_trace){
	.key="ath12k_scan_trace=",.type=cmd_cb_bool,
	.target.boolean=&scan_trace,.val_len=sizeof(scan_trace),
};

static uint32_t get32(const void*data){
	uint32_t value;
	memcpy(&value,data,4);
	return le32toh(value);
}

static void trace_ba(struct ath12k_radio*r,unsigned stage,const void*data,size_t length){
	static const char*const names[]={"TX","WMI RX","data RX"};
	struct ath12k_ba_trace trace;
	if(!ath12k_trace_ba(data,length,&trace))return;
	if(__atomic_fetch_add(&r->ba_logged[stage],1,__ATOMIC_RELAXED)>=8)return;
	dev_dbg(r->ar->mhi.cntrl_dev,
		"ath12k BA %s: type %#x action %u tid %u window %u sequence %u status %u timeout %u",
		names[stage], trace.type, trace.action, trace.tid,
		trace.window, trace.sequence, trace.status, trace.timeout);
}

static void trace_scan(struct ath12k_radio*r,const struct ath12k_wmi_command*c,
	const char*name,const uint8_t country[2]){
	if(!scan_trace||r->trace_commands>=8)return;
	unsigned sequence=++r->trace_commands;
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k scan wire %u %s country %c%c bytes %u",
		sequence,name,country[0],country[1],(unsigned)c->length);
	for(unsigned offset=0;offset<c->length;offset+=32){
		uint32_t words[8]={0};
		for(unsigned i=0;i<8&&offset+i*4+4<=c->length;i++)words[i]=get32(c->data+offset+i*4);
		dev_debug(r->ar->mhi.cntrl_dev,
			"ath12k scan wire %u offset %u: %08x %08x %08x %08x %08x %08x %08x %08x",
			sequence,offset,words[0],words[1],words[2],words[3],words[4],words[5],words[6],words[7]);
	}
}

static __attribute__((noinline)) int fixed(struct ath12k_radio*r,unsigned id,unsigned tag,
	const uint32_t*words,unsigned count,const struct ath12k_wmi_expect*reply){
	struct ath12k_wmi_command command;
	int error=ath12k_wmi_command(&command,id,tag,words,count);
	return error?:ath12k_transport_command(r->ar,&command,reply);
}

static int parameter(struct ath12k_radio*r,unsigned id,unsigned value){
	uint32_t words[]={0,id,value};
	return fixed(r,ATH12K_WMI_VDEV_PARAM,ATH12K_WMI_TAG_VDEV_PARAM,words,3,NULL);
}

static __attribute__((noinline)) int station_power_save(struct ath12k_radio*r){
	static const struct{
		unsigned param,value;
	}params[]={
		{ATH12K_WMI_STA_PS_RX_WAKE_POLICY,ATH12K_WMI_STA_PS_RX_WAKE},
		{ATH12K_WMI_STA_PS_TX_WAKE_THRESHOLD,ATH12K_WMI_STA_PS_TX_WAKE_ALWAYS},
		{ATH12K_WMI_STA_PS_PSPOLL_COUNT,ATH12K_WMI_STA_PS_PSPOLL_NO_MAX},
	};
	struct ath12k_wmi_command command;
	int error;
	for(unsigned i=0;i<ARRAY_SIZE(params);i++){
		if((error=ath12k_wmi_sta_ps_param(&command,0,params[i].param,params[i].value)))
			return error;
		if((error=ath12k_transport_command_sync(r->ar,&command)))return error;
	}
	if((error=ath12k_wmi_sta_ps_mode(&command,0,ATH12K_WMI_STA_PS_DISABLED)))return error;
	if((error=ath12k_transport_command_sync(r->ar,&command)))return error;
	dev_debug(r->ar->mhi.cntrl_dev,
		"ath12k STA power save disabled: RX wake %u TX threshold %u PS-poll %u",
		params[0].value,params[1].value,params[2].value);
	return 0;
}

static int start(struct ieee80211_hw*hw){
	struct ath12k_radio*r=hw->priv;
	return ath12k_transport_ready(r->ar)?0:ENOTCONN;
}

static void stop(struct ieee80211_hw*hw){(void)hw;}

static int add_interface(struct ieee80211_hw*hw,struct ieee80211_vif*vif){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_command command;
	int error;
	if(r->created)return EBUSY;
	r->stage="VDEV create";
	if((error=ath12k_wmi_vdev_create(&command,0,r->pdev,r->chains,vif->addr)))return error;
	if((error=ath12k_transport_command(r->ar,&command,NULL)))return error;
	r->created=true;
	r->stage="VDEV parameters";
	if((error=ath12k_wmi_vdev_encap(&command,0,false,ATH12K_TX_NATIVE))||
		(error=ath12k_transport_command(r->ar,&command,NULL))||
		(error=ath12k_wmi_vdev_encap(&command,0,true,ATH12K_TX_NATIVE))||
		(error=ath12k_transport_command(r->ar,&command,NULL))||
		(error=parameter(r,34,r->chains))||
		(error=station_power_save(r))){
		uint32_t id=0;
		fixed(r,ATH12K_WMI_VDEV_DELETE,ATH12K_WMI_TAG_VDEV_DELETE,&id,1,NULL);
		r->created=false;
		return error;
	}
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k STA VDEV created on pdev %u PHY %u MAC %02x:%02x:%02x:%02x:%02x:%02x",
		r->pdev,r->phy,vif->addr[0],vif->addr[1],vif->addr[2],vif->addr[3],vif->addr[4],vif->addr[5]);
	return 0;
}

static void remove_interface(struct ieee80211_hw*hw,struct ieee80211_vif*vif){
	struct ath12k_radio*r=hw->priv;
	uint32_t words[]={0};
	int error=0;
	if(r->up){
		error=fixed(r,ATH12K_WMI_VDEV_DOWN,ATH12K_WMI_TAG_VDEV_DOWN,words,1,NULL);
		if(!error)r->up=false;
	}
	if(!error&&r->peer_created){
		error=ath12k_transport_peer(r->ar,0,r->peer.address,false,&r->peer);
		if(!error)r->peer_created=false;
	}
	(void)vif;
	if(!error&&r->started){
		struct ath12k_wmi_expect reply={.event=0x5002,.tag=ATH12K_WMI_TAG_VDEV_STOPPED,
			.status_offset=UINT_MAX,.minimum=4};
		error=fixed(r,ATH12K_WMI_VDEV_STOP,ATH12K_WMI_TAG_VDEV_STOP,words,1,&reply);
	}
	if(!error&&r->created)error=fixed(r,ATH12K_WMI_VDEV_DELETE,ATH12K_WMI_TAG_VDEV_DELETE,words,1,NULL);
	if(error&&error!=ENOTCONN)dev_warn(r->ar->mhi.cntrl_dev,"ath12k VDEV removal: %s",strerror(error));
	r->created=false,r->started=false,r->frequency=0;
}

static int config(struct ieee80211_hw*hw,uint32_t frequency){
	struct ath12k_radio*r=hw->priv;
	const struct ieee80211_channel*c=ieee80211_get_channel(hw->wiphy,frequency);
	struct ath12k_wmi_command command;
	struct ath12k_wmi_channel channel={.frequency=frequency};
	struct ath12k_wmi_expect reply={.event=0x5001,.tag=ATH12K_WMI_TAG_VDEV_STARTED,
		.status_offset=12,.minimum=40};
	int error;
	if(!r->created||!c||c->flags&IEEE80211_CHAN_DISABLED)return EINVAL;
	if(r->started&&r->frequency==frequency)return 0;
	channel.power=c->max_power,channel.passive=c->flags&IEEE80211_CHAN_NO_IR;
	channel.radar=c->flags&IEEE80211_CHAN_RADAR;
	if((error=ath12k_wmi_vdev_start(&command,0,&channel,r->chains,r->started)))return error;
	if((error=ath12k_transport_command(r->ar,&command,&reply))){
		dev_warn(r->ar->mhi.cntrl_dev,"ath12k VDEV start frequency %u failed: %s (%d)",
			frequency,strerror(error),error);
		return error;
	}
	r->started=true,r->frequency=frequency;
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k VDEV channel started: vdev 0 frequency %u PHY-mode %u chains %u",
		frequency,frequency<2500?1:0,r->chains);
	return ath12k_transport_tx_bank(r->ar,0);
}

static int prepare_peer(struct ieee80211_hw*hw,struct ieee80211_vif*vif){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_command command;
	int error;
	if(r->peer_created)return !memcmp(r->peer.address,vif->bssid,6)?0:EBUSY;
	if((error=ath12k_transport_peer(r->ar,0,vif->bssid,true,&r->peer)))return error;
	r->peer_created=true,r->authorized=false;
	memset(r->reorder,0,sizeof(r->reorder));
	if((error=ath12k_wmi_peer_routing(&command,0,vif->bssid)))goto fail;
	if((error=ath12k_transport_command(r->ar,&command,NULL)))goto fail;
	for(unsigned tid=0;tid<ATH12K_DP_PEER_TIDS;tid++){
		if((error=ath12k_transport_reorder(r->ar,tid,&r->reorder[tid])))goto fail;
		if((error=ath12k_wmi_peer_reorder(&command,0,vif->bssid,tid,r->reorder[tid])))goto fail;
		if((error=ath12k_transport_command_sync(r->ar,&command)))goto fail;
		dev_debug(r->ar->mhi.cntrl_dev,
			"ath12k peer RX queue setup: tid %u address %llx queue %u BA-window valid 1 size 1 CE-consumed 1",
			tid,(unsigned long long)r->reorder[tid],tid);
	}
	uint32_t cookie=0x720000|r->peer.id;
	struct ath12k_wmi_expect barrier={.event=ATH12K_WMI_ECHO,.tag=ATH12K_WMI_TAG_ECHO_EVENT,
		.id=cookie,.status_offset=UINT_MAX,.minimum=4};
	if((error=fixed(r,ATH12K_WMI_ECHO,ATH12K_WMI_TAG_ECHO,&cookie,1,&barrier)))goto fail;
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k peer RX queues submitted: vdev %u id %u address %02x:%02x:%02x:%02x:%02x:%02x AST %u hash %u echo %#x",
		r->peer.vdev,r->peer.id,r->peer.address[0],r->peer.address[1],r->peer.address[2],
		r->peer.address[3],r->peer.address[4],r->peer.address[5],r->peer.ast,r->peer.hash,cookie);
	return 0;
fail:
	if(!ath12k_transport_peer(r->ar,0,r->peer.address,false,&r->peer))r->peer_created=false;
	return error;
}

static int bss_changed(struct ieee80211_hw*hw,struct ieee80211_vif*vif){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_command command;
	struct ath12k_wmi_expect reply={.event=0x6006,.tag=434,.status_offset=UINT_MAX,.minimum=12};
	uint32_t words[8]={0};
	int error=0;
	if(!vif->assoc){
		uint64_t started=__atomic_exchange_n(&r->association_started,0,__ATOMIC_ACQ_REL);
		if(started){
			dev_debug(r->ar->mhi.cntrl_dev,"ath12k BA census: TX/WMI RX/data RX %u/%u/%u",
				__atomic_load_n(&r->ba_logged[0],__ATOMIC_RELAXED),
				__atomic_load_n(&r->ba_logged[1],__ATOMIC_RELAXED),
				__atomic_load_n(&r->ba_logged[2],__ATOMIC_RELAXED));
			uint64_t counts[16],total=0;
			for(unsigned i=0;i<16;i++){
				counts[i]=__atomic_load_n(&r->management_types[i],__ATOMIC_RELAXED)-r->association_rx[i];
				total+=counts[i];
			}
			dev_debug(r->ar->mhi.cntrl_dev,"ath12k association RX census: elapsed %llu total %llu assoc %llu reassoc %llu probe %llu beacon %llu auth %llu action %llu disassoc %llu deauth %llu invalid %llu",
				(unsigned long long)(timer_read_milliseconds()-started),(unsigned long long)total,
				(unsigned long long)counts[1],(unsigned long long)counts[3],
				(unsigned long long)counts[5],(unsigned long long)counts[8],
				(unsigned long long)counts[11],(unsigned long long)counts[13],
				(unsigned long long)counts[10],(unsigned long long)counts[12],(unsigned long long)(
				__atomic_load_n(&r->management_invalid,__ATOMIC_RELAXED)-r->association_invalid));
		}
		dev_debug(r->ar->mhi.cntrl_dev,"ath12k network RX totals: ARP/ICMP/IPv4 %llu/%llu/%llu",
			(unsigned long long)r->network_rx.seen[0],(unsigned long long)r->network_rx.seen[1],
			(unsigned long long)r->network_rx.seen[2]);
		ath12k_transport_rx_report(r->ar);
		r->authorized=false;
		if(r->up){
			error=fixed(r,ATH12K_WMI_VDEV_DOWN,ATH12K_WMI_TAG_VDEV_DOWN,words,1,NULL);
			if(!error)r->up=false;
		}
		if(!error&&r->peer_created){
			error=ath12k_transport_peer(r->ar,0,r->peer.address,false,&r->peer);
			if(!error)r->peer_created=false;
		}
		/* As mainline releases the channel: a vdev left started but down sends no auth frames. */
		if(!error&&r->started){
			struct ath12k_wmi_expect stopped={.event=0x5002,.tag=ATH12K_WMI_TAG_VDEV_STOPPED,
				.status_offset=UINT_MAX,.minimum=4};
			error=fixed(r,ATH12K_WMI_VDEV_STOP,ATH12K_WMI_TAG_VDEV_STOP,words,1,&stopped);
			if(!error){
				r->started=false;
				r->frequency=0;
			}
		}
		return error;
	}
	if(!r->peer_created||!r->peer.mapped||!r->started||memcmp(vif->bssid,r->peer.address,6))return ENOTCONN;
	if(r->up)return 0;
	r->stage="peer association";
	const struct cfg80211_bss*bss=&vif->wdev->bss;
	if((error=parameter(r,0x8002,0)))goto fail;
	if((error=ath12k_wmi_peer_assoc(&command,0,vif->bssid,vif->aid,vif->assoc_capability,
		bss->freq,bss->ies,bss->ie_len,vif->wdev->mfp,vif->wme)))goto fail;
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k association policy: caps %#x flags %#x rate caps %#x NSS %u PHY %u legacy rates %u HT rates %u WME %u",
		get32(command.data+32),get32(command.data+28),get32(command.data+52),get32(command.data+56),
		get32(command.data+64),get32(command.data+76),get32(command.data+80),vif->wme);
	if((error=ath12k_transport_command(r->ar,&command,r->assoc_confirm?&reply:NULL)))goto fail;
	words[1]=vif->aid;
	memcpy(words+2,vif->bssid,6);
	words[2]=le32toh(words[2]),words[3]=le32toh(words[3]);
	r->stage="VDEV up";
	if((error=fixed(r,ATH12K_WMI_VDEV_UP,ATH12K_WMI_TAG_VDEV_UP,words,8,NULL)))goto fail;
	r->up=true;
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k native association ready: AID %u frequency %u confirm %u",
		vif->aid,r->frequency,r->assoc_confirm);
	return 0;
fail:
	dev_warn(r->ar->mhi.cntrl_dev,"ath12k %s failed: %s",r->stage,strerror(error));
	return error;
}

static int conf_tx(struct ieee80211_hw*hw,struct ieee80211_vif*vif,
	const struct ieee80211_tx_queue_params params[IEEE80211_NUM_ACS]){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_command command;
	if(!r->started||vif->wdev!=hw->wiphy->wdev)return ENOTCONN;
	int error=ath12k_wmi_wmm(&command,0,params);
	if(!error)error=ath12k_transport_command_sync(r->ar,&command);
	for(unsigned i=0;i<IEEE80211_NUM_ACS;i++)
		dev_debug(r->ar->mhi.cntrl_dev,"ath12k WMM config: AC %u AIFS %u CW %u/%u TXOP %u ACM %u status %d",
			i,params[i].aifs,params[i].cw_min,params[i].cw_max,params[i].txop,params[i].acm,error);
	return error;
}

static int set_key(struct ieee80211_hw*hw,enum set_key_cmd operation,
	struct ieee80211_vif*vif,struct ieee80211_key_conf*key){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_command command;
	struct ath12k_wmi_expect reply={.event=0x5003,.tag=ATH12K_WMI_TAG_KEY_COMPLETE,
		.id=key->keyidx,.id_offset=12,.status_offset=20,.minimum=24};
	unsigned cipher=key->cipher==WLAN_CIPHER_SUITE_CCMP?4:
		key->cipher==WLAN_CIPHER_SUITE_AES_CMAC?7:
		key->cipher==WLAN_CIPHER_SUITE_TKIP&&!key->pairwise?2:0;
	uint64_t pn=0;
	int error;
	if(!cipher)return EOPNOTSUPP;
	if(!r->peer_created||!r->peer.mapped||memcmp(vif->bssid,r->peer.address,6))
		return operation==DISABLE_KEY?0:ENOTCONN;
	for(unsigned i=0;i<6;i++)pn|=(uint64_t)key->rx_pn[i]<<(8*i);
	error=ath12k_wmi_install_key(&command,0,vif->bssid,key->keyidx,key->pairwise,
		operation==SET_KEY?cipher:0,operation==SET_KEY?key->key:NULL,
		operation==SET_KEY?key->keylen:0,pn);
	if(!error)dev_debug(r->ar->mhi.cntrl_dev,
		"ath12k key request: vdev 0 peer %02x:%02x:%02x:%02x:%02x:%02x index %u flags %#x cipher %u length %u RSC %llu",
		vif->bssid[0],vif->bssid[1],vif->bssid[2],vif->bssid[3],vif->bssid[4],vif->bssid[5],
		key->keyidx,!key->pairwise,operation==SET_KEY?cipher:0,operation==SET_KEY?key->keylen:0,
		(unsigned long long)pn);
	if(!error)error=ath12k_transport_command(r->ar,&command,&reply);
	crypto_memzero(&command,sizeof(command));
	if(!error&&key->pairwise&&key->cipher==WLAN_CIPHER_SUITE_CCMP)
		error=ath12k_transport_replay(r->ar,r->reorder,operation==SET_KEY);
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k key %s: index %u pairwise %u status %d",
		operation==SET_KEY?"install":"remove",key->keyidx,key->pairwise,error);
	return error;
}

static int set_station_authorized(struct ieee80211_hw*hw,struct ieee80211_vif*vif,bool authorized){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_command command;
	if(!r->peer_created||!r->peer.mapped||!r->up||memcmp(vif->bssid,r->peer.address,6))
		return authorized?ENOTCONN:0;
	if(r->authorized==authorized)return 0;
	int error=ath12k_wmi_peer_authorize(&command,0,vif->bssid,authorized);
	if(!error)error=ath12k_transport_command(r->ar,&command,NULL);
	if(!error)r->authorized=authorized;
	if(!error&&authorized)ath12k_transport_census_start(r->ar,
		r->frequency<2500?r->radio.phy2g:r->radio.phy5g,r->frequency);
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k peer authorization %u status %d",authorized,error);
	return error;
}

static int transmit(struct ieee80211_hw*hw,struct ieee80211_vif*vif,struct sk_buff*skb){
	struct ath12k_radio*r=hw->priv;
	int error=EOPNOTSUPP;
	if(hw->wiphy->reg_pending){kfree_skb(skb);return EBUSY;}
	if(skb->len>=28&&!(get32(skb->data)&0xfc)){
		for(unsigned i=0;i<16;i++)r->association_rx[i]=__atomic_load_n(&r->management_types[i],__ATOMIC_RELAXED);
		r->association_invalid=__atomic_load_n(&r->management_invalid,__ATOMIC_RELAXED);
		__atomic_store_n(&r->association_started,timer_read_milliseconds(),__ATOMIC_RELEASE);
		for(unsigned offset=24;offset<MIN(skb->len,152U);offset+=16){
			uint8_t bytes[16]={0};
			unsigned size=MIN(skb->len-offset,16U);
			memcpy(bytes,skb->data+offset,size);
			dev_debug(r->ar->mhi.cntrl_dev,"ath12k association TX body: offset %u bytes %u %08x %08x %08x %08x",
				offset-24,size,get32(bytes),get32(bytes+4),get32(bytes+8),get32(bytes+12));
		}
	}
	trace_ba(r,0,skb->data,skb->len);
	if(skb->len>=24&&!(get32(skb->data)&0x0c))
		error=ath12k_transport_mgmt(r->ar,0,r->frequency,skb->data,skb->len);
	else if(skb->len>=24&&(get32(skb->data)&0xfc)==8&&vif->assoc&&r->up&&r->peer.mapped){
		struct ath12k_tx_request request={.encap=ATH12K_TX_NATIVE,
			.cipher=(get32(skb->data)&IEEE80211_FCTL_PROTECTED)?6:7,
			.pdev=r->pdev,.lmac=r->lmac,.tid=16,
			.ast=r->peer.ast,.hash=r->peer.hash&15};
		error=ath12k_transport_tx(r->ar,&request,skb->data,skb->len);
	}
	if(skb->len>=24){
		unsigned type=get32(skb->data)&0xfc;
		if(type==0xb0||type==0)
			dev_debug(r->ar->mhi.cntrl_dev,"ath12k MLME TX subtype %#x length %u frequency %u status %d",
				type,skb->len,r->frequency,error);
	}
	kfree_skb(skb);
	return error;
}

static int scan(struct ieee80211_hw*hw,struct cfg80211_scan_request*request){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_command command;
	unsigned id=0xa000|((r->scan_id+1)&0xfff);
	int error;
	if(!r->created)return ENETDOWN;
	if(r->scan_cookie)return EBUSY;
	if((error=ath12k_wmi_scan_start(&command,0,id,request->freqs,request->n_channels,
		request->ssid,request->ssid_len,request->active)))return error;
	trace_scan(r,&command,"start",hw->wiphy->country);
	r->scan_id=id,r->scan_cookie=request->cookie,r->scan_deadline=timer_read_milliseconds()+25000;
	r->scan_cancelled=false;
	error=ath12k_transport_command(r->ar,&command,NULL);
	if(error&&!ath12k_transport_ready(r->ar)){
		__atomic_store_n(&r->failed,true,__ATOMIC_RELEASE);
		return 0;
	}
	if(error)r->scan_cookie=0;
	return error;
}

static void cancel_scan(struct ieee80211_hw*hw){
	struct ath12k_radio*r=hw->priv;
	uint32_t words[]={0xa001,r->scan_id,0,0,r->pdev};
	if(!r->scan_cookie||r->scan_cancelled)return;
	r->scan_cancelled=true;
	r->scan_deadline=timer_read_milliseconds()+5000;
	int error=fixed(r,ATH12K_WMI_SCAN_STOP,ATH12K_WMI_TAG_SCAN_STOP,words,5,NULL);
	if(error)__atomic_store_n(&r->failed,true,__ATOMIC_RELEASE);
}

#ifdef CONFIG_FULL_SELFTEST
void ath12k_radio_test_cancel_scan(struct ieee80211_hw*hw){cancel_scan(hw);}
int ath12k_radio_test_start_scan(struct ieee80211_hw*hw,struct cfg80211_scan_request*request){return scan(hw,request);}
#endif

static int set_country(struct ieee80211_hw*hw,const uint8_t alpha2[2]){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_reg_domain domain;
	struct ath12k_wmi_command command;
	int error;
	if(!r->ar->hw->current_cc)return EOPNOTSUPP;
	if((error=ath12k_transport_regulatory(r->ar,r->phy,&domain)))return error;
	if(domain.generation!=r->reg_generation)return EAGAIN;
	if((error=ath12k_wmi_set_country(&command,r->pdev,alpha2)))return error;
	r->reg_deadline=timer_read_milliseconds()+5000;
	error=ath12k_transport_command(r->ar,&command,NULL);
	if(error){
		/* A transport failure leaves firmware application uncertain. */
		memcpy(hw->wiphy->requested_country,alpha2,2);
		hw->wiphy->reg_requested=true,hw->wiphy->reg_pending=true,hw->wiphy->reg_status=error;
		cfg80211_update_state(hw->wiphy->wdev);
	}
	return error;
}

static int set_indoor(struct ieee80211_hw*hw,bool indoor){
	struct ath12k_radio*r=hw->priv;
	struct ath12k_wmi_reg_domain domain;
	int error=ath12k_transport_regulatory(r->ar,r->phy,&domain);
	(void)indoor;
	if(error)return error;
	return domain.status?EREMOTEIO:domain.generation==r->reg_generation?0:EAGAIN;
}

/* A replaced PTK must not encrypt frames, such as M4, that are still in the TX ring. */
static int flush_tx(struct ieee80211_hw*hw){
	struct ath12k_radio*r=hw->priv;
	int error=ath12k_transport_flush(r->ar,200);
	if(error)
		dev_warn(r->ar->mhi.cntrl_dev,"ath12k TX flush before key change: %s",strerror(error));
	return error;
}

static const struct ieee80211_ops operations={
	.start=start,.stop=stop,.add_interface=add_interface,.remove_interface=remove_interface,
	.config=config,.conf_tx=conf_tx,.tx=transmit,.hw_scan=scan,.cancel_hw_scan=cancel_scan,
	.prepare_peer=prepare_peer,.bss_info_changed=bss_changed,
	.set_country=set_country,.set_indoor=set_indoor,.set_key=set_key,.flush=flush_tx,
	.set_station_authorized=set_station_authorized,
};

static void receive(void*context,const struct ath12k_rx_info*info){
	struct ath12k_radio*r=context;
	struct sk_buff*skb;
	unsigned stream=info->decrypted?(info->multicast?1:(info->frame_control&0xfc)==0x88?3:2):0;
	r->data_rx++;
	if(r->data_logged[stream]<8){
		r->data_logged[stream]++;
		dev_dbg(r->ar->mhi.cntrl_dev,
			"ath12k RX lookup: peer %u expected %u vdev %u metadata %#x tid %u queue %#llx number %u multicast %u TA %02x:%02x:%02x:%02x:%02x:%02x",
			info->peer, r->peer.id, info->vdev, info->peer_meta,
			info->tid, (unsigned long long)info->queue,
			info->queue_number, info->multicast,
			info->transmitter[0], info->transmitter[1],
			info->transmitter[2], info->transmitter[3],
			info->transmitter[4], info->transmitter[5]);
		unsigned fc=info->length>=2?info->data[0]|info->data[1]<<8:0;
		unsigned header=(fc&0xfc)==0x88?26:24;
		bool snap=info->length>=header+8&&!memcmp(info->data+header,"\xaa\xaa\3\0\0\0",6);
		dev_dbg(r->ar->mhi.cntrl_dev,
			"ath12k data RX: length %u format %u cipher %u encrypted %u decrypted %u first %u last %u pad %u freq %u fc %#x original %#x key %u octet %#x PN %llu SNAP %u",
			info->length, info->format, info->cipher,
			info->encrypted, info->decrypted, info->first,
			info->last, info->pad, info->frequency, fc,
			info->frame_control, info->key, info->key_octet,
			(unsigned long long)info->pn, snap);
	}
	if(info->format<=1)trace_ba(r,2,info->data,info->length);
	if(__atomic_load_n(&r->stopping,__ATOMIC_ACQUIRE)||info->length<24||info->length>1800)return;
	if(!(skb=alloc_skb(info->length,0)))return;
	size_t length;
	int error=ath12k_rx_mpdu(info,skb->data,info->length,&length);
	if(error){
		if(r->data_drops++<8)dev_debug(r->ar->mhi.cntrl_dev,"ath12k RX frame drop: status %d format %u key %u tid %u fc %#x length %u first %u last %u",
			error,info->format,info->key,info->tid,info->frame_control,info->length,info->first,info->last);
		kfree_skb(skb);return;
	}
	skb_put(skb,length);
	memset(skb->cb,0,sizeof(skb->cb));
	ath12k_rx_status(info,IEEE80211_SKB_RXCB(skb));
	struct ath12k_frame_trace trace;
	if(ath12k_trace_frame(skb->data,skb->len,&trace)&&ath12k_trace_sample(&r->network_rx,&trace)){
		dev_dbg(r->ar->mhi.cntrl_dev,
			"ath12k network RX: protocol %#x operation %u source %u.%u.%u.%u destination %u.%u.%u.%u id %u sequence %u multicast %u key %u flags %#x PN %llu IP-id %u IP-protocol %u",
			trace.protocol, trace.operation,
			trace.source[0], trace.source[1], trace.source[2],
			trace.source[3], trace.destination[0],
			trace.destination[1], trace.destination[2],
			trace.destination[3], trace.id, trace.sequence,
			info->multicast, info->key,
			IEEE80211_SKB_RXCB(skb)->flag,
			(unsigned long long)info->pn, trace.ip_id,
			trace.ip_protocol);
	}
	ieee80211_rx_irqsafe(r->hw,skb);
}

static int register_radio(struct ath12k_radio*r){
	struct ath12k_wmi_caps*caps=zalloc(sizeof(*caps));
	struct ath12k_wmi_reg_domain domain;
	struct ath12k_wmi_command*command=zalloc(sizeof(*command));
	struct ath12k_wmi_channel channels[64];
	struct ath12k_wmi_radio_caps radio;
	int error=ENOMEM;
	if(!caps||!command)goto out;
	if((error=ath12k_transport_caps(r->ar,caps)))goto out;
	if((error=ath12k_wmi_select_radio(caps,r->ar->hw->single_pdev,&radio)))goto out;
	r->radio=radio;
	r->pdev=radio.pdev,r->phy=radio.phy,r->lmac=radio.lmac;
	r->chains=MIN(caps->service.rf_chains,2U);
	r->assoc_confirm=ath12k_wmi_service_supported(caps,79);
	if(!r->described){
		for(unsigned i=0;i<caps->num_mac;i++){
			const struct ath12k_wmi_mac_phy*m=&caps->mac[i];
			dev_debug(r->ar->mhi.cntrl_dev,"ath12k MAC bounds: mode %u PHY %u pdev %u lmac %u bands %x, 2G %u-%u 5G %u-%u",
				m->mode,m->phy,m->pdev,m->lmac,m->bands,m->low2g,m->high2g,m->low5g,m->high5g);
		}
		for(unsigned i=0;i<caps->num_reg;i++){
			const struct ath12k_wmi_reg_phy*p=&caps->reg[i];
			dev_debug(r->ar->mhi.cntrl_dev,"ath12k HAL bounds: PHY %u 2G %u-%u 5G %u-%u",
				p->phy,p->low2g,p->high2g,p->low5g,p->high5g);
		}
		dev_debug(r->ar->mhi.cntrl_dev,"ath12k selected native PHY %u pdev %u lmac %u bands 0x%x",
			r->phy,r->pdev,r->lmac,radio.bands);
		dev_debug(r->ar->mhi.cntrl_dev,"ath12k native band bounds: 2G PHY %u %u-%u 5G PHY %u %u-%u",
			radio.phy2g,radio.low2g,radio.high2g,radio.phy5g,radio.low5g,radio.high5g);
		r->described=true;
	}
	r->stage="regulatory rules";
	if((error=ath12k_transport_regulatory(r->ar,r->phy,&domain)))goto out;
	for(unsigned i=0;i<domain.count;i++){
		const struct ath12k_wmi_rule*p=&domain.rules[i];
		dev_debug(r->ar->mhi.cntrl_dev,"ath12k native rule: PHY %u %u-%u BW %u power %u flags %x",
			r->phy,p->low,p->high,p->bandwidth,p->power,p->flags);
	}
	if((error=ath12k_reg_channels(&radio,&domain,r->channels,&r->num_channels,false)))goto out;
	if(!r->num_channels){error=ENODEV;goto out;}
	if(!r->checked){
		uint32_t cookie=0x210400;
		struct ath12k_wmi_expect reply={.event=ATH12K_WMI_ECHO,.tag=ATH12K_WMI_TAG_ECHO_EVENT,
			.id=cookie,.status_offset=UINT_MAX,.minimum=4};
		r->stage="post-HTT firmware response";
		if((error=ath12k_wmi_command(command,ATH12K_WMI_ECHO,ATH12K_WMI_TAG_ECHO,&cookie,1)))goto out;
		if((error=ath12k_transport_command(r->ar,command,&reply)))goto out;
		r->checked=true;
		dev_debug(r->ar->mhi.cntrl_dev,"ath12k post-HTT firmware response received");
	}
	for(unsigned i=0;i<r->num_channels;i++)channels[i]=(struct ath12k_wmi_channel){
		.frequency=r->channels[i].center_freq,.power=r->channels[i].max_power,
		.passive=r->channels[i].flags&IEEE80211_CHAN_NO_IR,
		.radar=r->channels[i].flags&IEEE80211_CHAN_RADAR,
	};
	if((error=ath12k_wmi_scan_channels(command,r->pdev,channels,r->num_channels)))goto out;
	trace_scan(r,command,"channels",domain.country);
	r->stage="scan channel list";
	if((error=ath12k_transport_command(r->ar,command,NULL)))goto out;
	if((error=ath12k_transport_reg_applied(r->ar,r->phy,domain.generation)))goto out;
	r->hw->wiphy->channels=r->channels,r->hw->wiphy->n_channels=r->num_channels;
	memcpy(r->hw->wiphy->country,domain.country,2);
	memcpy(r->hw->wiphy->requested_country,domain.country,2);
	r->reg_generation=domain.generation,r->hw->wiphy->reg_generation=1;
	memcpy(r->hw->wiphy->perm_addr,caps->address,6);
	r->stage="MAC registration";
	if((error=ath12k_transport_rx(r->ar,receive,r)))goto out;
	error=ieee80211_register_hw(r->hw);
	if(!error){
		r->registered=true;
		dev_info(r->ar->mhi.cntrl_dev,"ath12k native radio: %u channels, country %c%c",
			r->num_channels,domain.country[0],domain.country[1]);
	}
out:
	free(command),free(caps);
	return error;
}

static int update_regulatory(struct ath12k_radio*r){
	struct wiphy*p=r->hw->wiphy;
	struct ath12k_wmi_reg_domain domain,*latest=NULL;
	struct ieee80211_channel channels[64];
	struct ath12k_wmi_channel list[64];
	struct ath12k_wmi_command*command=NULL;
	unsigned count;
	int error;
	mutex_lock_uninterruptible(&p->lock);
	error=ath12k_transport_regulatory(r->ar,r->phy,&domain);
	if(error)goto out;
	if(domain.generation==r->reg_generation&&r->indoor==p->indoor){
		if(r->reg_deadline&&timer_read_milliseconds()>=r->reg_deadline){
			r->reg_deadline=0;
			cfg80211_regulatory_timeout(p);
			dev_warn(r->ar->mhi.cntrl_dev,"ath12k country response timed out; radio remains blocked");
		}
		goto out;
	}
	if(domain.status){
		if((error=ath12k_transport_reg_applied(r->ar,r->phy,domain.generation)))goto out;
		r->reg_generation=domain.generation;
		if(r->reg_deadline||p->reg_status==ETIMEDOUT){
			r->reg_deadline=0;
			cfg80211_regulatory_done(p,EREMOTEIO);
		}
		goto out;
	}
	cfg80211_regulatory_block(p);
	if((error=ath12k_reg_channels(&r->radio,&domain,channels,&count,p->indoor)))goto out;
	if(!count){error=EACCES;goto out;}
	command=zalloc(sizeof(*command)),latest=zalloc(sizeof(*latest));
	if(!command||!latest){error=ENOMEM;goto out;}
	for(unsigned i=0;i<count;i++)list[i]=(struct ath12k_wmi_channel){
		.frequency=channels[i].center_freq,.power=channels[i].max_power,
		.passive=channels[i].flags&IEEE80211_CHAN_NO_IR,
		.radar=channels[i].flags&IEEE80211_CHAN_RADAR,
	};
	if((error=ath12k_wmi_scan_channels(command,r->pdev,list,count)))goto out;
	trace_scan(r,command,"channels",domain.country);
	if((error=ath12k_transport_command(r->ar,command,NULL)))goto out;
	if((error=ath12k_transport_regulatory(r->ar,r->phy,latest)))goto out;
	if(latest->generation!=domain.generation)goto out;
	if((error=cfg80211_regulatory_update(p,channels,count,domain.country)))goto out;
	if((error=ath12k_transport_reg_applied(r->ar,r->phy,domain.generation))){
		if(error==EAGAIN){p->reg_pending=true;cfg80211_update_state(p->wdev);error=0;}
		goto out;
	}
	r->reg_generation=domain.generation,r->indoor=p->indoor;
	if(!p->reg_requested)r->reg_deadline=0;
	dev_debug(r->ar->mhi.cntrl_dev,"ath12k runtime regulatory update: country %c%c, %u channels, generation %llu",
		domain.country[0],domain.country[1],count,(unsigned long long)domain.generation);
out:
	if(error){p->reg_pending=true,p->reg_status=error;cfg80211_update_state(p->wdev);}
	free(command),free(latest);
	mutex_unlock(&p->lock);
	return error;
}

static int event(struct ath12k_radio*r,const struct sk_buff*skb){
	unsigned id=skb->len>=4?get32(skb->data)&0xffffff:0;
	int error;
	if(id==0x7001){
		struct ath12k_wmi_mgmt_rx frame;
		struct sk_buff*rx;
		if((error=ath12k_wmi_mgmt_decode(skb->data,skb->len,&frame))){
			__atomic_add_fetch(&r->management_invalid,1,__ATOMIC_RELAXED);
			return error;
		}
		if(!r->ar->hw->single_pdev&&frame.pdev!=r->pdev)return 0;
		unsigned type=get32(frame.data)&0xfc;
		unsigned subtype=type>>4;
		__atomic_add_fetch(&r->management_types[subtype],1,__ATOMIC_RELAXED);
		trace_ba(r,1,frame.data,frame.length);
		if((type==0xb0||type==0x10)&&frame.length>=30){
			unsigned off=type==0xb0?28:26;
			const uint8_t*data=frame.data;
			dev_debug(r->ar->mhi.cntrl_dev,"ath12k MLME RX subtype %#x frequency %u status %u",
				type,frame.frequency,data[off]|data[off+1]<<8);
		}
		if((type==0xa0||type==0xc0)&&frame.length>=26)
			dev_debug(r->ar->mhi.cntrl_dev,"ath12k disconnect RX: subtype %x reason %u",
				type,get32(frame.data+22)>>16);
		if((type==0xa0||type==0xc0)&&frame.length>=24&&
			!memcmp(frame.data+10,r->peer.address,6))ath12k_transport_rx_report(r->ar);
		if(!(rx=alloc_skb(frame.length,0)))return ENOMEM;
		skb_put_data(rx,frame.data,frame.length);
		memset(rx->cb,0,sizeof(rx->cb));
		*IEEE80211_SKB_RXCB(rx)=(struct ieee80211_rx_status){.freq=frame.frequency,
			.signal=frame.signal*100,.flag=(get32(frame.data)&IEEE80211_FCTL_PROTECTED)?IEEE80211_RX_DECRYPTED:0};
		ieee80211_rx_irqsafe(r->hw,rx);
		__atomic_add_fetch(&r->management_rx,1,__ATOMIC_RELAXED);
	}else if(id==0x3001){
		const void*data;
		size_t bytes;
		uint64_t cookie=0;
		bool aborted=false;
		if((error=ath12k_wmi_find(skb->data,skb->len,ATH12K_WMI_TAG_SCAN,&data,&bytes)))return error;
		if(bytes<28)return EBADMSG;
		mutex_lock_uninterruptible(&r->hw->wiphy->lock);
		if(r->scan_cookie&&!get32(data+20)&&get32(data+12)==0xa001&&get32(data+16)==r->scan_id&&
			(get32(data)&(BIT(1)|BIT(4)|BIT(5)|BIT(6)))){
			cookie=r->scan_cookie;
			r->scan_cookie=0;
			aborted=r->scan_cancelled||get32(data+4)!=0||!(get32(data)&BIT(1));
		}
		mutex_unlock(&r->hw->wiphy->lock);
		if(cookie)ieee80211_scan_completed(r->hw,cookie,aborted);
	}
	return 0;
}

void ath12k_radio_events(work_struct*work){
	struct ath12k_radio*r=container_of(to_delayed_work(work),struct ath12k_radio,events_work);
	struct sk_buff*skb;
	unsigned service;
	int error;
	if(__atomic_load_n(&r->stopping,__ATOMIC_ACQUIRE))return;
	for(unsigned i=0;i<64;i++){
		error=ath12k_transport_receive(r->ar,&service,&skb);
		if(error==EAGAIN)break;
		if(error==EOVERFLOW){
			if(r->event_losses++<4)
				dev_warn(r->ar->mhi.cntrl_dev,"ath12k asynchronous events lost; retaining cached regulatory state");
			continue;
		}
		if(error){
			dev_error(r->ar->mhi.cntrl_dev,"ath12k native radio failed at events: %s",strerror(error));
			__atomic_store_n(&r->failed,true,__ATOMIC_RELEASE);
			return;
		}
		if(service==0x100&&skb->len>=4&&(get32(skb->data)&0xffffff)==0x3001){
			/* State callbacks may wait for cfg80211; management RX must not. */
			struct sk_buff*old=NULL;
			uintn_t flags=spinlock_lock_irqsave(&r->state_events.lock);
			if(r->state_events.qlen>=256)old=__skb_dequeue(&r->state_events);
			__skb_queue_tail(&r->state_events,skb);
			spinlock_unlock_irqrestore(&r->state_events.lock,flags);
			kfree_skb(old);
			continue;
		}
		error=service==0x100?event(r,skb):0;
		if(service!=0x100)ath12k_transport_discard(r->ar,service,skb->data,skb->len);
		kfree_skb(skb);
		if(error&&r->event_losses++<4)
			dev_warn(r->ar->mhi.cntrl_dev,"ath12k asynchronous event discarded: %s",strerror(error));
	}
	if(!__atomic_load_n(&r->stopping,__ATOMIC_ACQUIRE))
		queue_delayed_work(r->events_queue,&r->events_work,1);
}

#ifdef CONFIG_FULL_SELFTEST
int ath12k_radio_test_event(struct ath12k_radio*radio,const struct sk_buff*skb){return event(radio,skb);}
#endif

static void radio_work(work_struct*work){
	struct ath12k_radio*r=container_of(to_delayed_work(work),struct ath12k_radio,work);
	struct sk_buff*skb;
	int error;
	if(__atomic_load_n(&r->stopping,__ATOMIC_ACQUIRE))return;
	if(!r->registered){
		error=register_radio(r);
		if(error==EAGAIN&&!strcmp(r->stage,"regulatory rules")&&
			 timer_read_milliseconds()<r->deadline)goto again;
		if(error)goto fail;
		queue_delayed_work(r->events_queue,&r->events_work,0);
	}
	r->stage="state events";
	for(unsigned i=0;i<64;i++){
		if(!(skb=skb_dequeue(&r->state_events)))break;
		error=event(r,skb);
		kfree_skb(skb);
		if(error&&error!=EBADMSG)goto fail;
	}
	r->stage="runtime regulatory update";
	if((error=update_regulatory(r)))goto fail;
	uint64_t timed_out_scan=0;
	mutex_lock_uninterruptible(&r->hw->wiphy->lock);
	if(r->scan_cookie&&timer_read_milliseconds()>=r->scan_deadline){
		if(r->scan_cancelled){
			timed_out_scan=r->scan_cookie;
			r->scan_cookie=0;
			dev_warn(r->ar->mhi.cntrl_dev,"ath12k scan cancellation timed out; completing it aborted");
		}
		else cancel_scan(r->hw);
	}
	mutex_unlock(&r->hw->wiphy->lock);
	if(timed_out_scan)ieee80211_scan_completed(r->hw,timed_out_scan,true);
	if(error)goto fail;
again:
	if(!__atomic_load_n(&r->stopping,__ATOMIC_ACQUIRE))queue_delayed_work(r->queue,&r->work,10);
	return;
fail:
	dev_error(r->ar->mhi.cntrl_dev,"ath12k native radio failed at %s: %s",r->stage?:"events",strerror(error));
	__atomic_store_n(&r->failed,true,__ATOMIC_RELEASE);
}

int ath12k_radio_schedule(struct ath12k_pci*ar){
	struct ath12k_radio*r;
	if(ar->radio)return __atomic_load_n(&ar->radio->failed,__ATOMIC_ACQUIRE)?EIO:0;
	if(!(r=zalloc(sizeof(*r))))return ENOMEM;
	if(!(r->hw=ieee80211_alloc_hw(0,&operations))){free(r);return ENOMEM;}
	/* Group TKIP is installed in hardware and Michael failures are reported. */
	if(r->hw->wiphy->n_ciphers<ARRAY_SIZE(r->hw->wiphy->ciphers))
		r->hw->wiphy->ciphers[r->hw->wiphy->n_ciphers++]=WLAN_CIPHER_SUITE_TKIP;
	if(!(r->queue=alloc_ordered_workqueue("ath12k-radio",0))){ieee80211_free_hw(r->hw);free(r);return ENOMEM;}
	if(!(r->events_queue=alloc_ordered_workqueue("ath12k-events",0))){
		destroy_workqueue(r->queue),ieee80211_free_hw(r->hw),free(r);
		return ENOMEM;
	}
	r->ar=ar,r->hw->priv=r,r->deadline=timer_read_milliseconds()+30000;
	skb_queue_head_init(&r->state_events);
	INIT_DELAYED_WORK(&r->work,radio_work);
	INIT_DELAYED_WORK(&r->events_work,ath12k_radio_events);
	ar->radio=r;
	queue_delayed_work(r->queue,&r->work,0);
	return 0;
}

void ath12k_radio_quiesce(struct ath12k_pci*ar){
	struct ath12k_radio*r=ar->radio;
	if(!r)return;
	if(r->registered){
		mutex_lock_uninterruptible(&r->hw->wiphy->lock);
		r->hw->wiphy->closing=true;
		mutex_unlock(&r->hw->wiphy->lock);
	}
	__atomic_store_n(&r->stopping,true,__ATOMIC_RELEASE);
	cancel_delayed_work_sync(&r->work);
	cancel_delayed_work_sync(&r->events_work);
	ath12k_transport_rx(ar,NULL,NULL);
}

int ath12k_radio_stop(struct ath12k_pci*ar){
	struct ath12k_radio*r=ar->radio;
	int error;
	if(!r)return 0;
	if(r->registered){
		mutex_lock_uninterruptible(&r->hw->wiphy->lock);
		uint64_t cookie=r->scan_cookie;
		r->scan_cookie=0;
		if(cookie)r->scan_cancelled=true;
		mutex_unlock(&r->hw->wiphy->lock);
		if(cookie)ieee80211_scan_completed(r->hw,cookie,true);
		ieee80211_flush_queues(r->hw);
		error=ieee80211_unregister_hw(r->hw);
		if(error)return error;
	}
	ieee80211_free_hw(r->hw);
	struct sk_buff*skb;
	while((skb=skb_dequeue(&r->state_events)))kfree_skb(skb);
	destroy_workqueue(r->events_queue);
	destroy_workqueue(r->queue);
	free(r),ar->radio=NULL;
	return 0;
}
