/* SPDX-License-Identifier: GPL-2.0-only */
#include"core.h"

bool cfg80211_valid_country(const uint8_t alpha2[2]){
	return alpha2&&((alpha2[0]=='0'&&alpha2[1]=='0')||
		(alpha2[0]>='A'&&alpha2[0]<='Z'&&alpha2[1]>='A'&&alpha2[1]<='Z'));
}

int cfg80211_set_country(struct wiphy*p,const uint8_t alpha2[2]){
	int r;
	if(!cfg80211_valid_country(alpha2))return EINVAL;
	if(p->closing)return ENODEV;
	if(p->reg_pending||p->scanning||p->wdev->state!=CFG80211_IDLE||
		cfg80211_rsn_managed(p->wdev))return EBUSY;
	if(!memcmp(p->country,alpha2,2))return 0;
	if(!p->ops->set_country)return EOPNOTSUPP;
	r=p->ops->set_country(p,alpha2);
	if(r)return r;
	memcpy(p->requested_country,alpha2,2);
	p->reg_pending=true,p->reg_requested=true,p->reg_status=EINPROGRESS;
	cfg80211_update_state(p->wdev);
	return 0;
}

int cfg80211_set_indoor(struct wiphy*p,bool indoor){
	int r;
	if(p->closing)return ENODEV;
	if(p->reg_pending||p->scanning||p->wdev->state!=CFG80211_IDLE||
		cfg80211_rsn_managed(p->wdev))return EBUSY;
	if(p->indoor==indoor)return 0;
	if(!p->ops->set_indoor)return EOPNOTSUPP;
	if((r=p->ops->set_indoor(p,indoor)))return r;
	p->indoor=indoor,p->reg_pending=true,p->reg_status=EINPROGRESS;
	p->n_bss=0;
	cfg80211_update_state(p->wdev);
	return 0;
}

void cfg80211_regulatory_block(struct wiphy*p){
	p->reg_pending=true;
	cfg80211_rsn_stop(p->wdev);
	if(p->scanning&&p->ops->abort_scan)p->ops->abort_scan(p);
	if(p->wdev->state!=CFG80211_IDLE&&p->ops->disconnect)
		p->ops->disconnect(p,p->wdev,3);
	p->n_bss=0;
	cfg80211_update_state(p->wdev);
}

void cfg80211_regulatory_done(struct wiphy*p,int status){
	p->reg_pending=false,p->reg_requested=false,p->reg_status=status;
	cfg80211_event(p->wdev,"RegulatoryChange",status,NULL,0,false);
}

void cfg80211_regulatory_timeout(struct wiphy*p){
	if(!p->reg_pending)return;
	p->reg_status=ETIMEDOUT;
	cfg80211_event(p->wdev,"RegulatoryChange",ETIMEDOUT,NULL,0,false);
}

int cfg80211_regulatory_update(struct wiphy*p,const struct ieee80211_channel*channels,
	size_t count,const uint8_t alpha2[2]){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if((!channels&&count)||count>CFG80211_MAX_CHANNELS||!alpha2)return EINVAL;
	if(p->closing)return ENODEV;
	if(p->scanning||p->wdev->state!=CFG80211_IDLE)return EBUSY;
	for(size_t i=0;i<count;i++){
		if(!channels[i].center_freq||channels[i].max_power<0||channels[i].max_power>255||
			channels[i].flags&~(IEEE80211_CHAN_DISABLED|IEEE80211_CHAN_NO_IR|IEEE80211_CHAN_RADAR))return EINVAL;
		for(size_t j=0;j<i;j++)if(channels[j].center_freq==channels[i].center_freq)return EINVAL;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<count;i++){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"frequency");ipcbus_write_int(&w,channels[i].center_freq);
		ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,channels[i].flags);
		ipcbus_write_key(&w,"max_power_dbm");ipcbus_write_int(&w,channels[i].max_power);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r&&p->regulatory)r=ipcbus_kproperty_set(p->regulatory,data,len);
	ipcbus_writer_fini(&w);
	if(r)return r;
	if(count)memmove(p->reg_channels,channels,count*sizeof(*channels));
	p->channels=p->reg_channels,p->n_channels=count;
	memcpy(p->country,alpha2,2);
	p->n_bss=0,p->reg_generation++;
	if(p->reg_requested&&memcmp(p->requested_country,alpha2,2)){
		if(p->reg_status!=ETIMEDOUT)p->reg_status=EINPROGRESS;
		cfg80211_event(p->wdev,"RegulatoryChange",p->reg_status,NULL,0,false);
	}else cfg80211_regulatory_done(p,0);
	return 0;
}
