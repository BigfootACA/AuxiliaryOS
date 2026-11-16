/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/net/ethernet.h>
#include<kernel/time/timer.h>
#include"core.h"

#define BSS_EXPIRE_MS 30000U

bool cfg80211_valid_ies(const uint8_t*ies,size_t len){
	if(len&&!ies)return false;
	while(len){
		if(len<2||ies[1]>len-2)return false;
		size_t n=ies[1]+2;
		ies+=n;
		len-=n;
	}
	return true;
}

int cfg80211_inform_bss(struct wiphy*p,uint32_t freq,int32_t signal,const uint8_t*bssid,
	uint16_t capability,uint16_t interval,const uint8_t*ies,size_t len){
	const struct ieee80211_channel*chan=ieee80211_get_channel(p,freq);
	const uint8_t*ssid=NULL;
	size_t ssid_len=0,slot=0;
	uint64_t oldest=UINT64_MAX;
	if(!chan||(chan->flags&IEEE80211_CHAN_DISABLED)||!bssid||
		!ethernet_address_valid(bssid)||!(capability&1)||!interval||
		len>CFG80211_MAX_IE_LEN||!cfg80211_valid_ies(ies,len))return EINVAL;
	for(size_t off=0;off<len;off+=ies[off+1]+2){
		if(ies[off]!=0)continue;
		if(ssid||ies[off+1]>IEEE80211_MAX_SSID_LEN)return EINVAL;
		ssid=ies+off+2;
		ssid_len=ies[off+1];
	}
	if(!ssid)return EINVAL;
	for(size_t i=0;i<p->n_bss;i++){
		if(p->bss[i].freq==freq&&!memcmp(p->bss[i].bssid,bssid,6)){slot=i;goto found;}
		if(p->bss[i].seen<oldest)oldest=p->bss[slot=i].seen;
	}
	if(p->n_bss<CFG80211_MAX_BSS)slot=p->n_bss++;
found:
	p->bss[slot]=(struct cfg80211_bss){
		.freq=freq,.signal=signal,.capability=capability,.beacon_interval=interval,
		.ssid_len=ssid_len,.ie_len=len,.seen=timer_read_milliseconds(),
	};
	memcpy(p->bss[slot].bssid,bssid,6);
	memcpy(p->bss[slot].ssid,ssid,ssid_len);
	memcpy(p->bss[slot].ies,ies,len);
	return 0;
}

struct cfg80211_bss*cfg80211_get_bss(struct wiphy*p,const uint8_t*bssid,uint32_t freq){
	uint64_t now=timer_read_milliseconds();
	for(size_t i=0;i<p->n_bss;i++)
		if(p->bss[i].freq==freq&&!memcmp(p->bss[i].bssid,bssid,6)&&
			now-p->bss[i].seen<BSS_EXPIRE_MS)return &p->bss[i];
	return NULL;
}

int cfg80211_start_scan(struct wiphy*p,const struct cfg80211_scan_request*req){
	int r;
	if(!p->ops->scan)return EOPNOTSUPP;
	if(p->closing)return ENODEV;
	if(p->reg_pending||p->scanning||p->wdev->state!=CFG80211_IDLE)return EBUSY;
	if(p->scan_cookie>=INT64_MAX)return EOVERFLOW;
	if(!req->n_channels||req->n_channels>CFG80211_MAX_CHANNELS||
		req->ssid_len>IEEE80211_MAX_SSID_LEN)return EINVAL;
	for(size_t i=0;i<req->n_channels;i++){
		const struct ieee80211_channel*ch=ieee80211_get_channel(p,req->freqs[i]);
		if(!ch||(ch->flags&IEEE80211_CHAN_DISABLED))return EINVAL;
	}
	p->scan_req=*req;
	p->scan_req.cookie=++p->scan_cookie;
	__atomic_store_n(&p->scan_tracker->started,p->scan_cookie,__ATOMIC_RELEASE);
	p->scanning=true;
	r=p->ops->scan(p,&p->scan_req);
	if(r){
		p->scanning=false;
		__atomic_store_n(&p->scan_tracker->completed,p->scan_cookie,__ATOMIC_RELEASE);
	}
	cfg80211_update_state(p->wdev);
	return r;
}

void cfg80211_scan_done(struct wiphy*p,uint64_t cookie,bool aborted){
	if(!p->scanning||cookie!=p->scan_req.cookie)return;
	p->scanning=false;
	__atomic_store_n(&p->scan_tracker->completed,cookie,__ATOMIC_RELEASE);
	p->scan_generation++;
	cfg80211_event(p->wdev,"ScanDone",aborted?ECANCELED:0,NULL,0,false);
	cfg80211_rsn_scan_done(p->wdev,aborted);
}

void cfg80211_write_bss(ipcbus_writer*w,const struct cfg80211_bss*b){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"bssid");ipcbus_write_blob(w,b->bssid,6);
	ipcbus_write_key(w,"ssid");ipcbus_write_blob(w,b->ssid,b->ssid_len);
	ipcbus_write_key(w,"frequency");ipcbus_write_int(w,b->freq);
	ipcbus_write_key(w,"signal_mbm");ipcbus_write_int(w,b->signal);
	ipcbus_write_key(w,"capability");ipcbus_write_int(w,b->capability);
	ipcbus_write_key(w,"beacon_interval");ipcbus_write_int(w,b->beacon_interval);
	ipcbus_write_key(w,"age_ms");ipcbus_write_int(w,timer_read_milliseconds()-b->seen);
	ipcbus_write_key(w,"ies");ipcbus_write_blob(w,b->ies,b->ie_len);
	ipcbus_write_map_end(w);
}
