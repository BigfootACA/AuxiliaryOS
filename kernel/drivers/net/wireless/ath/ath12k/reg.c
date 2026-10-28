/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<kernel/net/cfg80211.h>
#include"wmi-control.h"
#include"radio.h"

static void channel_add(const struct ath12k_wmi_radio_caps*mac,
	const struct ath12k_wmi_reg_domain*domain,unsigned frequency,
	struct ieee80211_channel*channels,unsigned*count,bool indoor){
	unsigned power=20,flags=0;
	bool found=false;
	if(frequency<2500){
		if(!(mac->bands&1)||(mac->low2g&&frequency<mac->low2g)||
			(mac->high2g&&frequency>mac->high2g))return;
	}else if(!(mac->bands&2)||(mac->low5g&&frequency<mac->low5g)||
		(mac->high5g&&frequency>mac->high5g))return;
	for(unsigned i=0;i<domain->count;i++){
		const struct ath12k_wmi_rule*rule=&domain->rules[i];
		if(rule->low>frequency-10||rule->high<frequency+10||rule->bandwidth<20)continue;
		found=true,power=MIN(power,rule->power);
		if(rule->flags&(BIT(0)|BIT(6)|BIT(11)))flags|=IEEE80211_CHAN_DISABLED;
		/* DFS and firmware NO_IR remain passive indoors. */
		if((rule->flags&(BIT(1)|BIT(3)))||(!indoor&&(rule->flags&BIT(9))))
			flags|=IEEE80211_CHAN_NO_IR;
		if(rule->flags&BIT(3))flags|=IEEE80211_CHAN_RADAR;
	}
	if(!found||flags&IEEE80211_CHAN_DISABLED)return;
	channels[(*count)++]=(struct ieee80211_channel){
		.center_freq=frequency,.max_power=power,.flags=flags,
	};
}

int ath12k_reg_channels(const struct ath12k_wmi_radio_caps*mac,
	const struct ath12k_wmi_reg_domain*domain,struct ieee80211_channel*channels,unsigned*count,bool indoor){
	if(!mac||!domain||!channels||!count)return EINVAL;
	*count=0;
	if(!domain->valid||domain->status||domain->count>ARRAY_SIZE(domain->rules))return EBADMSG;
	for(unsigned i=0;i<domain->count;i++){
		const struct ath12k_wmi_rule*r=&domain->rules[i];
		if(r->low>=r->high||!r->bandwidth||r->bandwidth>r->high-r->low||
			r->bandwidth>320||r->power>255)return EBADMSG;
	}
	for(unsigned f=2412;f<=2472;f+=5)channel_add(mac,domain,f,channels,count,indoor);
	channel_add(mac,domain,2484,channels,count,indoor);
	for(unsigned f=5180;f<=5320;f+=20)channel_add(mac,domain,f,channels,count,indoor);
	for(unsigned f=5500;f<=5720;f+=20)channel_add(mac,domain,f,channels,count,indoor);
	for(unsigned f=5745;f<=5885;f+=20)channel_add(mac,domain,f,channels,count,indoor);
	return 0;
}
