/* SPDX-License-Identifier: GPL-2.0-only */
#include"ieee80211_i.h"

bool ieee80211_wmm_params(const void*ies,size_t length,
	struct ieee80211_tx_queue_params params[IEEE80211_NUM_ACS]){
	struct ieee80211_tx_queue_params parsed[IEEE80211_NUM_ACS]={0};
	bool found=false;
	if(!params||!cfg80211_valid_ies(ies,length))return false;
	for(size_t offset=0;offset<length;){
		const uint8_t*ie=ies+offset;
		offset+=ie[1]+2;
		if(ie[0]!=221||ie[1]<4||memcmp(ie+2,"\x00\x50\xf2\x02",4))continue;
		if(ie[1]<6)return false;
		if(ie[6]!=1)continue;
		if(found||ie[1]!=24||ie[7]!=1)return false;
		unsigned seen=0;
		for(unsigned i=0;i<IEEE80211_NUM_ACS;i++){
			const uint8_t*ac=ie+10+i*4;
			unsigned aci=(ac[0]>>5)&3,queue=aci<2?aci+2:3-aci;
			if(seen&(1U<<aci))return false;
			seen|=1U<<aci;
			parsed[queue]=(struct ieee80211_tx_queue_params){
				.cw_min=(1U<<(ac[1]&15))-1,.cw_max=(1U<<(ac[1]>>4))-1,
				.txop=ieee80211_get_le16(ac+2),.aifs=MAX(ac[0]&15,2),.acm=!!(ac[0]&16)};
			if(!parsed[queue].cw_min||parsed[queue].cw_min>parsed[queue].cw_max)return false;
		}
		found=true;
	}
	if(found)memcpy(params,parsed,sizeof(parsed));
	return found;
}

int ieee80211_wmm_config(struct ieee80211_local*l,const void*ies,size_t length){
	struct ieee80211_tx_queue_params params[IEEE80211_NUM_ACS];
	if(!l->wmm_requested||!l->ops->conf_tx||!ieee80211_wmm_params(ies,length,params))return 0;
	if(l->vif.wme&&!memcmp(params,l->vif.tx_conf,sizeof(params)))return 0;
	int r=l->ops->conf_tx(&l->hw,&l->vif,params);
	if(r)return r;
	memcpy(l->vif.tx_conf,params,sizeof(params));
	l->vif.wme=true;
	return 0;
}
