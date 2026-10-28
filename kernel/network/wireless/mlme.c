/* SPDX-License-Identifier: GPL-2.0-only */
#include"core.h"

int cfg80211_authenticate(struct wireless_dev*d,struct cfg80211_auth_request*req){
	struct wiphy*p=d->wiphy;
	int r;
	bool continuation=d->state==CFG80211_AUTHENTICATING&&d->auth_type==3&&req->auth_type==3;
	if(p->reg_pending||p->scanning||(d->state!=CFG80211_IDLE&&!continuation))return EBUSY;
	if(!req->bss||!p->ops->auth)return EINVAL;
	if(req->auth_type>=32||!(p->auth_types&(1U<<req->auth_type)))return EOPNOTSUPP;
	const struct ieee80211_channel*c=ieee80211_get_channel(p,req->bss->freq);
	if(!c||(c->flags&(IEEE80211_CHAN_DISABLED|IEEE80211_CHAN_NO_IR)))return EACCES;
	if(continuation){
		if(memcmp(req->bss->bssid,d->bss.bssid,6)||req->bss->freq!=d->bss.freq)return EINVAL;
		return p->ops->auth(p,d,req);
	}
	d->authorized=false;
	d->privacy=false;
	d->mfp=false;
	d->connecting=false;
	d->assoc_ie_len=0;
	d->auth_type=req->auth_type;
	d->bss=*req->bss;
	d->state=CFG80211_AUTHENTICATING;
	r=p->ops->auth(p,d,req);
	if(r)d->state=CFG80211_IDLE;
	cfg80211_update_state(d);
	return r;
}

int cfg80211_associate(struct wireless_dev*d,struct cfg80211_assoc_request*req){
	int r;
	if(d->wiphy->reg_pending)return EBUSY;
	if(d->state!=CFG80211_AUTHENTICATED)return ENOTCONN;
	if(!d->wiphy->ops->assoc)return EOPNOTSUPP;
	if(!req->bss||memcmp(req->bss->bssid,d->bss.bssid,6)||req->bss->freq!=d->bss.freq||
		req->ie_len>CFG80211_MAX_IE_LEN||!cfg80211_valid_ies(req->ie,req->ie_len))return EINVAL;
	if(req->mfp&&!d->wiphy->mfp)return EOPNOTSUPP;
	if(!!(d->bss.capability&0x10)!=req->privacy)return EINVAL;
	d->privacy=req->privacy;
	d->mfp=req->mfp;
	d->state=CFG80211_ASSOCIATING;
	r=d->wiphy->ops->assoc(d->wiphy,d,req);
	if(r)d->state=CFG80211_AUTHENTICATED;
	cfg80211_update_state(d);
	return r;
}

void cfg80211_rx_auth(struct wireless_dev*d,const uint8_t*frame,size_t len,uint16_t status,bool done){
	if(d->state!=CFG80211_AUTHENTICATING)return;
	if(cfg80211_rsn_auth(d,frame,len,status))return;
	if(status){d->state=CFG80211_IDLE;d->connecting=false;}
	else if(done)d->state=CFG80211_AUTHENTICATED;
	cfg80211_event(d,"Authenticate",status,frame,len,true);
	if(d->connecting&&d->state==CFG80211_AUTHENTICATED){
		struct cfg80211_assoc_request req={.bss=&d->bss,.ie=d->assoc_ie,
			.ie_len=d->assoc_ie_len,.privacy=d->privacy,.mfp=d->mfp};
		int r=cfg80211_associate(d,&req);
		if(r){d->connecting=false;cfg80211_event(d,"ConnectFailed",r,NULL,0,false);}
	}
}

void cfg80211_rx_assoc_resp(struct wireless_dev*d,const uint8_t*frame,size_t len,uint16_t status){
	if(d->state!=CFG80211_ASSOCIATING)return;
	d->connecting=false;
	d->state=status?CFG80211_AUTHENTICATED:CFG80211_ASSOCIATED;
	d->authorized=!status&&!d->privacy;
	netdev_set_carrier(d->netdev,!status);
	cfg80211_event(d,"Associate",status,frame,len,true);
	cfg80211_rsn_assoc(d,status);
}

void cfg80211_disconnected(struct wireless_dev*d,uint16_t reason){
	crypto_sae_free(d->sae);
	d->sae=NULL;
	d->state=CFG80211_IDLE;
	d->authorized=false;
	d->privacy=false;
	d->mfp=false;
	d->connecting=false;
	d->assoc_ie_len=0;
	memset(&d->bss,0,sizeof(d->bss));
	netdev_set_carrier(d->netdev,false);
	cfg80211_rsn_lost(d,reason?ECONNRESET:0);
	cfg80211_event(d,"Disconnected",reason,NULL,0,false);
}

void cfg80211_mgmt_timeout(struct wireless_dev*d){
	if(d->state!=CFG80211_AUTHENTICATING&&d->state!=CFG80211_ASSOCIATING)return;
	if(cfg80211_rsn_managed(d)){
		cfg80211_rsn_timeout(d);
		cfg80211_event(d,"Timeout",ETIMEDOUT,NULL,0,false);
		return;
	}
	d->state=CFG80211_IDLE;
	d->connecting=false;
	cfg80211_rsn_lost(d,ETIMEDOUT);
	cfg80211_event(d,"Timeout",ETIMEDOUT,NULL,0,false);
}

void cfg80211_rx_control_port(struct wireless_dev*d,const uint8_t*frame,size_t len){
	if(cfg80211_rsn_managed(d)){cfg80211_rsn_rx(d,frame,len);return;}
	if(d->state==CFG80211_ASSOCIATED)cfg80211_event(d,"ControlPortRx",0,frame,len,true);
}

void cfg80211_rx_mgmt(struct wireless_dev*d,const uint8_t*frame,size_t len){
	cfg80211_event(d,"Frame",0,frame,len,true);
}
