/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "wireless-test"
#include"wireless-peer.h"
#include"../../network/wireless/core.h"
#include<stdio.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/radio/rfkill.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/time/timer.h>
#include<stdio.h>

static unsigned checks,failures;
static unsigned prepared,detached;
static uint16_t assoc_capability;
static bool fail_prepare,fail_assoc;
static unsigned country_requests,indoor_requests;
static unsigned wmm_configured;
static bool assoc_wme;

static int conf_tx(struct ieee80211_hw*hw,struct ieee80211_vif*vif,
	const struct ieee80211_tx_queue_params params[IEEE80211_NUM_ACS]){
	(void)hw;(void)vif;
	if(params[IEEE80211_AC_BE].cw_min!=15||params[IEEE80211_AC_BE].cw_max!=1023||
		params[IEEE80211_AC_BK].aifs!=7||params[IEEE80211_AC_VI].txop!=94||
		params[IEEE80211_AC_VO].txop!=47)return EINVAL;
	wmm_configured++;
	return 0;
}

static int indoor_request(struct ieee80211_hw*hw,bool indoor){
	(void)hw;(void)indoor;
	indoor_requests++;
	return 0;
}

static int country_request(struct ieee80211_hw*hw,const uint8_t alpha2[2]){
	(void)hw;
	if(memcmp(alpha2,"US",2))return EOPNOTSUPP;
	country_requests++;
	return 0;
}

static int prepare_peer(struct ieee80211_hw*hw,struct ieee80211_vif*vif){
	(void)hw;(void)vif;
	prepared++;
	return fail_prepare?EIO:0;
}

static int bss_changed(struct ieee80211_hw*hw,struct ieee80211_vif*vif){
	(void)hw;
	if(!vif->assoc)detached++;
	else assoc_capability=vif->assoc_capability,assoc_wme=vif->wme;
	return vif->assoc&&fail_assoc?EIO:0;
}
#define CHECK(_expr) do{checks++;if(!(_expr)){log_error("wireless check line %u: %s",__LINE__,#_expr);failures++;goto out;}}while(0)

static struct device link_device;

static int link_block(rfkill*radio,bool blocked){
	(void)radio;(void)blocked;
	return 0;
}

static const rfkill_ops link_ops={.set_block=link_block};

static bool link_string(const char*path,const char*name,char*out,size_t size){
	uint64_t buffer[64];
	size_t len;
	const char*value;
	if(ipcbus_kproperty_get(path,name,buffer,sizeof(buffer),&len,NULL))
		return false;
	value=ipcbus_view_string(ipcbus_view_root(buffer,len,NULL),NULL);
	if(!value)return false;
	strlcpy(out,value,size);
	return true;
}

static bool link_int(const char*path,const char*name,int64_t*out){
	uint64_t buffer[64];
	size_t len;
	if(ipcbus_kproperty_get(path,name,buffer,sizeof(buffer),&len,NULL))
		return false;
	return ipcbus_view_int(ipcbus_view_root(buffer,len,NULL),out);
}

static bool link_null(const char*path,const char*name){
	uint64_t buffer[64];
	size_t len;
	return !ipcbus_kproperty_get(path,name,buffer,sizeof(buffer),&len,NULL)&&
		ipcbus_view_type(ipcbus_view_root(buffer,len,NULL))==IPCBUS_TYPE_NULL;
}

static int wireless_call(ipcbus_kconn*bus,const char*path,const char*method,ipcbus_writer*w){
	const void*data=NULL;
	size_t len=0,reply_len=0;
	uint64_t reply[32];
	int r,status=0;
	if(w&&(r=ipcbus_writer_finish(w,&data,&len)))return r;
	r=selftest_wait_call(bus,path,method,data,len,reply,sizeof(reply),&reply_len,&status,0);
	return r?r:status<0?-status:status;
}

static int wireless_event(ipcbus_kconn*bus,const char*type,int expected){
	selftest_wait_loop_state("wireless service delivers the requested event",
		"type=%s expected_status=%d matching_event=0",type,expected){
		struct ipcbus_recv_ent ent;
		size_t count=0;
		int r=selftest_wait_recv(bus,NULL,0,&ent,1,&count);
		if(r)return r;
		if(!count)continue;
		ipcbus_view v=ipcbus_kconn_value(bus,&ent);
		const char*name=ipcbus_view_string(ipcbus_view_get(v,"type"),NULL);
		int64_t status=-1;
		bool match=name&&!strcmp(name,type);
		if(match)ipcbus_view_int(ipcbus_view_get(v,"status"),&status);
		uint32_t handle=ent.handle;
		ipcbus_kconn_recv(bus,&handle,1,NULL,0,0,&count);
		if(match)return status==expected?0:EPROTO;
	}
}

static void wireless_bss_args(ipcbus_writer*w,const uint8_t*addr){
	ipcbus_writer_reset(w);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"bssid");ipcbus_write_blob(w,addr,6);
	ipcbus_write_key(w,"frequency");ipcbus_write_int(w,2412);
	ipcbus_write_map_end(w);
}

struct wireless_rx_test{completion done;unsigned count;bool bad;};

static int wireless_receive(net_device*dev,uint16_t protocol,const void*data,size_t len,const net_packet_info*info,void*priv){
	struct wireless_rx_test*t=priv;
	(void)dev;(void)protocol;(void)info;
	if(len!=4||memcmp(data,"wifi",4))t->bad=true;
	t->count++;
	complete(&t->done);
	return 0;
}

static int unprotected_receive_test(struct ieee80211_hw*hw,ipcbus_kconn*bus){
	struct ieee80211_local*l=hw_to_local(hw);
	struct sk_buff*skb=NULL;
	int result=EIO;
	uint64_t before=l->rx_results[IEEE80211_RX_CONTROL];
	CHECK(!l->keys[0].valid&&!l->wdev.authorized);
	CHECK((skb=alloc_skb(36,0)));
	uint8_t*frame=skb_put_zero(skb,36);
	frame[0]=8,frame[1]=2;
	memcpy(frame+4,l->vif.addr,6);
	memcpy(frame+10,l->vif.bssid,6);memcpy(frame+16,l->vif.bssid,6);
	ieee80211_put_le16(frame+22,220<<4);
	memcpy(frame+24,"\xaa\xaa\3\0\0\0\x88\x8e\2\3\0\0",12);
	*IEEE80211_SKB_RXCB(skb)=(struct ieee80211_rx_status){.freq=2412,
		.keyidx=255,.pn=UINT64_MAX,.tid=16};
	ieee80211_rx_irqsafe(hw,skb);skb=NULL;
	ieee80211_flush_queues(hw);
	CHECK(l->rx_results[IEEE80211_RX_CONTROL]==before+1);
	CHECK(!wireless_event(bus,"ControlPortRx",0));
	result=0;
out:
	kfree_skb(skb);
	return result;
}

static int protected_receive_test(struct ieee80211_hw*hw,struct wireless_rx_test*rx){
	struct ieee80211_local*l=hw_to_local(hw);
	struct key_params params={.cipher=WLAN_CIPHER_SUITE_CCMP,.key=l->keys[0].conf.key,.key_len=16};
	struct sk_buff*skb=NULL,*replay=NULL;
	int result=EIO;
	bool pairwise=l->keys[0].offloaded;
	if(mac80211_config_ops.add_key(hw->wiphy,&l->wdev,2,false,&params))return EIO;
	l->keys[0].offloaded=l->keys[3].offloaded=true;
	for(unsigned i=0;i<4;i++){
		bool multicast=i&1,qos=i&2;
		size_t header=qos?26:24;
		unsigned count=rx->count;
		CHECK((skb=alloc_skb(header+12,0)));
		uint8_t*frame=skb_put_zero(skb,header+12);
		frame[0]=qos?0x88:8,frame[1]=0x42;
		memcpy(frame+4,l->vif.addr,6);
		if(multicast)memset(frame+4,255,6);
		memcpy(frame+10,l->vif.bssid,6);memcpy(frame+16,l->vif.bssid,6);
		memcpy(frame+header,"\xaa\xaa\3\0\0\0\x88\xb5wifi",12);
		*IEEE80211_SKB_RXCB(skb)=(struct ieee80211_rx_status){.freq=2412,
			.flag=IEEE80211_RX_DECRYPTED|IEEE80211_RX_PN_VALID,.pn=50+i,
			.keyidx=multicast?2:0,.tid=qos?0:16};
		CHECK((replay=skb_copy(skb,GFP_KERNEL)));
		ieee80211_rx_irqsafe(hw,skb);skb=NULL;
		CHECK(!selftest_wait_completion(&rx->done)&&rx->count==count+1&&!rx->bad);
		ieee80211_rx_irqsafe(hw,replay);replay=NULL;
		ieee80211_flush_queues(hw);
		CHECK(rx->count==count+1);
	}
	static const enum ieee80211_rx_result reasons[]={
		IEEE80211_RX_FREQ,IEEE80211_RX_DS,IEEE80211_RX_BSSID,IEEE80211_RX_DEST,
		IEEE80211_RX_FRAGMENT,IEEE80211_RX_QOS,IEEE80211_RX_TYPE,IEEE80211_RX_KEY,
		IEEE80211_RX_DUPLICATE,IEEE80211_RX_SNAP,IEEE80211_RX_LENGTH,IEEE80211_RX_REPLAY,
		IEEE80211_RX_UNAUTHORIZED,IEEE80211_RX_PLAINTEXT,IEEE80211_RX_STOPPED,
		IEEE80211_RX_VERSION,IEEE80211_RX_DECRYPT,IEEE80211_RX_ETHERNET,
	};
	for(unsigned i=0;i<ARRAY_SIZE(reasons);i++){
		unsigned count=rx->count;
		uint64_t before=l->rx_results[reasons[i]];
		CHECK((skb=alloc_skb(38,0)));
		uint8_t*frame=skb_put_zero(skb,38);
		frame[0]=8,frame[1]=0x42;
		memcpy(frame+4,l->vif.addr,6),memcpy(frame+10,l->vif.bssid,6);
		memcpy(frame+16,l->vif.bssid,6),memcpy(frame+24,"\xaa\xaa\3\0\0\0\x88\xb5wifi",12);
		ieee80211_put_le16(frame+22,(10+i)<<4);
		struct ieee80211_rx_status*status=IEEE80211_SKB_RXCB(skb);
		*status=(struct ieee80211_rx_status){.freq=2412,
			.flag=IEEE80211_RX_DECRYPTED|IEEE80211_RX_PN_VALID,.pn=100+i,.tid=16};
		if(i==0)status->freq=5180;
		if(i==1)frame[1]=0x41;
		if(i==2)frame[10]^=2;
		if(i==3)frame[4]^=2;
		if(i==4)frame[22]|=1;
		if(i==5)frame[0]=0x88,frame[24]=0x80;
		if(i==6)frame[0]=0x48;
		if(i==7)status->keyidx=4;
		if(i==8)frame[1]|=8,ieee80211_put_le16(frame+22,l->rx_sequence);
		if(i==9)frame[24]=0;
		if(i==10)status->flag|=IEEE80211_RX_8023,skb_trim(skb,13);
		if(i==11)status->pn=0;
		if(i==13)status->flag=0,frame[1]=2;
		if(i==15)frame[0]|=1;
		if(i==16)status->flag=0;
		if(i==17)frame[16]|=1;
		mutex_lock_uninterruptible(&hw->wiphy->lock);
		if(i==12)l->wdev.authorized=false;
		if(i==14)l->started=false;
		mutex_unlock(&hw->wiphy->lock);
		ieee80211_rx_irqsafe(hw,skb);skb=NULL;
		ieee80211_flush_queues(hw);
		mutex_lock_uninterruptible(&hw->wiphy->lock);
		if(i==12)l->wdev.authorized=true;
		if(i==14)l->started=true;
		mutex_unlock(&hw->wiphy->lock);
		CHECK(l->rx_results[reasons[i]]==before+1&&rx->count==count);
	}
	CHECK(l->rx_logged[0][2]==16);
	result=0;
out:
	kfree_skb(skb);kfree_skb(replay);
	l->keys[0].offloaded=pairwise;l->keys[3].offloaded=false;
	mac80211_config_ops.del_key(hw->wiphy,&l->wdev,2,false);
	return result;
}

static __attribute__((noinline)) int stripped_receive_test(struct ieee80211_hw*hw,struct wireless_rx_test*rx){
	struct ieee80211_local*l=hw_to_local(hw);
	struct key_params params={.cipher=WLAN_CIPHER_SUITE_CCMP,.key=l->keys[0].conf.key,.key_len=16};
	struct sk_buff*skb=NULL;
	int result=EIO;
	unsigned stripped=IEEE80211_RX_DECRYPTED|IEEE80211_RX_IV_STRIPPED|
		IEEE80211_RX_MIC_STRIPPED|IEEE80211_RX_MMIC_STRIPPED;
	struct{
		unsigned flags,pn,key;
		bool multicast,qos;
		enum ieee80211_rx_result result;
	}cases[]={
		{stripped|IEEE80211_RX_PN_VALID,1,1,true,false,IEEE80211_RX_DELIVER},
		{stripped|IEEE80211_RX_PN_VALID,1,1,true,false,IEEE80211_RX_REPLAY},
		{stripped|IEEE80211_RX_PN_VALID,1,1,true,true,IEEE80211_RX_DELIVER},
		{stripped|IEEE80211_RX_PN_VALID,2,0,true,false,IEEE80211_RX_REPLAY},
		{stripped,2,1,true,false,IEEE80211_RX_REPLAY},
		{stripped|IEEE80211_RX_PN_VALID,2,1,true,false,IEEE80211_RX_DELIVER},
		{stripped|IEEE80211_RX_PN_VALIDATED,0,255,false,false,IEEE80211_RX_DELIVER},
		{stripped|IEEE80211_RX_PN_VALID|IEEE80211_RX_PN_VALIDATED,0,0,false,false,IEEE80211_RX_DELIVER},
		{stripped|IEEE80211_RX_PN_VALID|IEEE80211_RX_PN_VALIDATED,0,0,false,true,IEEE80211_RX_DELIVER},
		{stripped|IEEE80211_RX_PN_VALID,0,0,false,false,IEEE80211_RX_REPLAY},
		{IEEE80211_RX_DECRYPTED|IEEE80211_RX_PN_VALID|IEEE80211_RX_PN_VALIDATED,
			0,1,true,false,IEEE80211_RX_REPLAY},
		{IEEE80211_RX_IV_STRIPPED|IEEE80211_RX_PN_VALIDATED,0,255,true,false,IEEE80211_RX_DECRYPT},
	};
	if(mac80211_config_ops.add_key(hw->wiphy,&l->wdev,1,false,&params))return EIO;
	l->keys[2].offloaded=true;
	CHECK(!l->keys[1].valid&&l->keys[2].valid);
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		size_t header=cases[i].qos?26:24;
		unsigned count=rx->count;
		uint64_t before=l->rx_results[cases[i].result];
		CHECK((skb=alloc_skb(header+12,0)));
		uint8_t*frame=skb_put_zero(skb,header+12);
		frame[0]=cases[i].qos?0x88:8,frame[1]=0x42;
		memcpy(frame+4,l->vif.addr,6);
		if(cases[i].multicast)memset(frame+4,255,6);
		memcpy(frame+10,l->vif.bssid,6);memcpy(frame+16,l->vif.bssid,6);
		ieee80211_put_le16(frame+22,(100+i)<<4);
		memcpy(frame+header,"\xaa\xaa\3\0\0\0\x88\xb5wifi",12);
		*IEEE80211_SKB_RXCB(skb)=(struct ieee80211_rx_status){.freq=2412,
			.flag=cases[i].flags,.pn=cases[i].pn,.keyidx=cases[i].key,.tid=cases[i].qos?0:16};
		ieee80211_rx_irqsafe(hw,skb);skb=NULL;
		ieee80211_flush_queues(hw);
		if(cases[i].result==IEEE80211_RX_DELIVER)CHECK(!selftest_wait_completion(&rx->done));
		CHECK(rx->count==count+(cases[i].result==IEEE80211_RX_DELIVER)&&!rx->bad);
		CHECK(l->rx_results[cases[i].result]==before+1);
	}
	CHECK(l->keys[2].hw_rx_pn[16]==2&&l->keys[2].hw_rx_pn[0]==1);
	result=0;
out:
	kfree_skb(skb);
	l->keys[2].offloaded=false;
	mac80211_config_ops.del_key(hw->wiphy,&l->wdev,1,false);
	return result;
}

static __attribute__((noinline)) int regulatory_test(struct ieee80211_hw*hw,ipcbus_kconn*bus,ipcbus_kconn*other){
	struct wiphy*p=hw->wiphy;
	struct wireless_dev*d=p->wdev;
	struct ieee80211_channel original[4],changed[4];
	ipcbus_writer w;
	bool locked=false;
	int result=EIO;
	uint8_t value[2048];
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	CHECK(p->n_channels==4);
	memcpy(original,p->channels,sizeof(original));
	memcpy(changed,original,sizeof(changed));
	country_requests=0;
	const char*invalid[]={"","U","USA","us","na","0A","12","U\n"};
	for(unsigned i=0;i<ARRAY_SIZE(invalid);i++){
		ipcbus_writer_reset(&w);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"alpha2");ipcbus_write_string(&w,invalid[i]);
		ipcbus_write_map_end(&w);
		CHECK(wireless_call(bus,d->path,"SetCountry",&w)==EINVAL);
	}
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"alpha2");ipcbus_write_string(&w,"US");
	ipcbus_write_map_end(&w);
	CHECK(wireless_call(other,d->path,"SetCountry",&w)==EACCES&&!country_requests);
	CHECK(!wireless_call(bus,d->path,"SetCountry",&w)&&country_requests==1);
	CHECK(p->reg_pending&&p->reg_status==EINPROGRESS&&!memcmp(p->country,"00",2));
	CHECK(!memcmp(p->requested_country,"US",2));
	CHECK(wireless_call(bus,d->path,"SetCountry",&w)==EBUSY&&country_requests==1);
	CHECK(wireless_call(bus,d->path,"Scan",NULL)==EBUSY);
	mutex_lock_uninterruptible(&p->lock);locked=true;
	struct cfg80211_auth_request auth={0};
	CHECK(cfg80211_authenticate(d,&auth)==EBUSY);
	cfg80211_regulatory_timeout(p);
	CHECK(p->reg_pending&&p->reg_status==ETIMEDOUT&&!memcmp(p->country,"00",2));
	mutex_unlock(&p->lock);locked=false;
	CHECK(wireless_call(bus,d->path,"Scan",NULL)==EBUSY);
	mutex_lock_uninterruptible(&p->lock);locked=true;
	cfg80211_regulatory_done(p,EREMOTEIO);
	CHECK(!p->reg_pending&&p->reg_status==EREMOTEIO&&!memcmp(p->channels,original,sizeof(original)));
	mutex_unlock(&p->lock);locked=false;
	CHECK(!wireless_call(bus,d->path,"SetCountry",&w)&&country_requests==2);
	changed[0].flags=IEEE80211_CHAN_NO_IR,changed[0].max_power=7;
	mutex_lock_uninterruptible(&p->lock);locked=true;
	cfg80211_regulatory_block(p);
	CHECK(!cfg80211_regulatory_update(p,changed,4,(const uint8_t*)"00"));
	CHECK(p->reg_pending&&p->reg_requested&&p->reg_status==EINPROGRESS);
	CHECK(!cfg80211_regulatory_update(p,changed,4,(const uint8_t*)"US"));
	CHECK(!p->reg_pending&&!p->reg_requested&&!p->reg_status&&p->reg_generation==2&&!memcmp(p->country,"US",2));
	changed[0].flags=0,changed[0].max_power=20;
	CHECK(p->channels[0].flags==IEEE80211_CHAN_NO_IR&&p->channels[0].max_power==7);
	changed[1].center_freq=changed[0].center_freq;
	CHECK(cfg80211_regulatory_update(p,changed,4,(const uint8_t*)"US")==EINVAL&&p->reg_generation==2);
	mutex_unlock(&p->lock);locked=false;
	char path[64];
	snprintf(path,sizeof(path),"/kernel/wireless/%s",p->name);
	CHECK(!ipcbus_kproperty_get(path,"Regulatory",value,sizeof(value),&len,NULL));
	ipcbus_view v=ipcbus_view_root(value,len,NULL);
	int64_t power,flags;
	CHECK(ipcbus_view_count(v)==4&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(v,0),"max_power_dbm"),&power)&&power==7&&
		ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(v,0),"flags"),&flags)&&flags==IEEE80211_CHAN_NO_IR);
	CHECK(!wireless_call(bus,d->path,"SetCountry",&w)&&country_requests==2);
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"frequencies");ipcbus_write_array_begin(&w);
	ipcbus_write_int(&w,2412);ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(bus,d->path,"Scan",&w));
	CHECK(p->scan_req.active&&p->scan_req.n_channels==1&&p->scan_req.freqs[0]==2412);
	CHECK(!wireless_event(bus,"ScanDone",0));
	mutex_lock_uninterruptible(&p->lock);locked=true;
	cfg80211_regulatory_block(p);
	CHECK(!cfg80211_regulatory_update(p,NULL,0,(const uint8_t*)"00")&&!p->n_channels);
	mutex_unlock(&p->lock);locked=false;
	CHECK(wireless_call(bus,d->path,"Scan",NULL)==EINVAL);
	mutex_lock_uninterruptible(&p->lock);locked=true;
	cfg80211_regulatory_block(p);
	CHECK(!cfg80211_regulatory_update(p,original,4,(const uint8_t*)"00"));
	mutex_unlock(&p->lock);locked=false;
	CHECK(!p->indoor);
	indoor_requests=0;
	CHECK(wireless_call(bus,d->path,"SetIndoor",NULL)==EINVAL);
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"indoor");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	CHECK(wireless_call(other,d->path,"SetIndoor",&w)==EACCES&&!indoor_requests&&!p->indoor);
	p->scanning=true;
	int busy=wireless_call(bus,d->path,"SetIndoor",&w);
	p->scanning=false;
	CHECK(busy==EBUSY&&!p->indoor&&!indoor_requests);
	CHECK(!wireless_call(bus,d->path,"SetIndoor",&w)&&p->indoor&&p->reg_pending&&indoor_requests==1);
	CHECK(wireless_call(bus,d->path,"Scan",NULL)==EBUSY);
	mutex_lock_uninterruptible(&p->lock);locked=true;
	CHECK(!cfg80211_regulatory_update(p,original,4,(const uint8_t*)"00"));
	mutex_unlock(&p->lock);locked=false;
	CHECK(!wireless_call(bus,d->path,"SetIndoor",&w)&&indoor_requests==1&&!p->reg_pending);
	CHECK(!ipcbus_kproperty_get(d->path,"State",value,sizeof(value),&len,NULL));
	bool indoor=false;
	CHECK(ipcbus_view_bool(ipcbus_view_get(ipcbus_view_root(value,len,NULL),"indoor"),&indoor)&&indoor);
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"indoor");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(bus,d->path,"SetIndoor",&w)&&!p->indoor&&p->reg_pending&&indoor_requests==2);
	mutex_lock_uninterruptible(&p->lock);locked=true;
	CHECK(!cfg80211_regulatory_update(p,original,4,(const uint8_t*)"00"));
	CHECK(!memcmp(p->channels,original,sizeof(original)));
	mutex_unlock(&p->lock);locked=false;
	result=0;
out:
	if(locked)mutex_unlock(&p->lock);
	ipcbus_writer_fini(&w);
	return result;
}

static struct ieee80211_key_conf tkip_installed;
static unsigned tkip_installs;
static bool offload_ccmp;
static unsigned flushes;

static int flush_result;

static int count_flush(struct ieee80211_hw*hw){
	(void)hw;
	flushes++;
	return flush_result;
}

/* Stands in for hardware TKIP; CCMP keeps the software path unless offload_ccmp. */
static int tkip_set_key(struct ieee80211_hw*hw,enum set_key_cmd cmd,
	struct ieee80211_vif*vif,struct ieee80211_key_conf*key){
	(void)hw;
	(void)vif;
	if(offload_ccmp&&key->cipher==WLAN_CIPHER_SUITE_CCMP)
		return 0;
	if(key->cipher!=WLAN_CIPHER_SUITE_TKIP)
		return EOPNOTSUPP;
	if(cmd==SET_KEY){
		tkip_installed=*key;
		tkip_installs++;
	}
	return 0;
}

static void psk_connect_args(ipcbus_writer*w){
	ipcbus_writer_reset(w);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ssid");ipcbus_write_string(w,"aux-hwsim");
	ipcbus_write_key(w,"security");ipcbus_write_string(w,"psk");
	ipcbus_write_key(w,"frequency");ipcbus_write_int(w,2412);
	ipcbus_write_key(w,"reconnect");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"credential");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"type");ipcbus_write_string(w,"passphrase");
	ipcbus_write_key(w,"value");ipcbus_write_blob(w,"password",8);
	ipcbus_write_map_end(w);ipcbus_write_map_end(w);
}

/* Hands mac80211 a group frame the hardware flagged as failing Michael. */
static int tkip_mic_failure(struct ieee80211_hw*hw,uint64_t tsc){
	struct ieee80211_local*l=hw_to_local(hw);
	uint64_t before=l->rx_results[IEEE80211_RX_MIC_FAILURE];
	struct sk_buff*skb=alloc_skb(36,0);
	if(!skb)
		return ENOMEM;
	uint8_t*frame=skb_put_zero(skb,36);
	frame[0]=8;
	frame[1]=0x42;
	memset(frame+4,255,6);
	memcpy(frame+10,l->vif.bssid,6);
	memcpy(frame+16,l->vif.bssid,6);
	memcpy(frame+24,"\xaa\xaa\3\0\0\0\x88\xb5wifi",12);
	*IEEE80211_SKB_RXCB(skb)=(struct ieee80211_rx_status){.freq=2412,
		.flag=IEEE80211_RX_DECRYPTED|IEEE80211_RX_PN_VALID|IEEE80211_RX_IV_STRIPPED|
			IEEE80211_RX_MIC_STRIPPED|IEEE80211_RX_MMIC_STRIPPED|IEEE80211_RX_MMIC_ERROR,
		.pn=tsc,.keyidx=1,.tid=16};
	ieee80211_rx_irqsafe(hw,skb);
	ieee80211_flush_queues(hw);
	return l->rx_results[IEEE80211_RX_MIC_FAILURE]==before+1?0:EIO;
}

static __attribute__((noinline)) int tkip_group_test(struct ieee80211_hw*hw,
	struct wireless_peer*peer,ipcbus_kconn*bus){
	struct ieee80211_local*local=hw_to_local(hw);
	struct wireless_dev*d=hw->wiphy->wdev;
	uint8_t expected[32];
	ipcbus_writer w;
	int result=EIO;
	ipcbus_writer_init(&w,NULL,0);
	psk_connect_args(&w);
	peer->tkip=1;
	/* A mixed network is no candidate until the driver offers TKIP. */
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"ConnectFailed",ENOENT));
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	hw->wiphy->ciphers[hw->wiphy->n_ciphers++]=WLAN_CIPHER_SUITE_TKIP;
	mutex_unlock(&hw->wiphy->lock);
	completion_init(&peer->group_done,"hwsim-group");
	tkip_installs=0;
	psk_connect_args(&w);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"Connected",0));
	CHECK(!selftest_wait_completion(&peer->group_done));
	CHECK(peer->station_ie[7]==2&&peer->station_ie[13]==4&&d->authorized);
	/* The installed key receives with the authenticator's Tx MIC half. */
	memcpy(expected,peer->gtk,16);
	memcpy(expected+16,peer->gtk+24,8);
	memcpy(expected+24,peer->gtk+16,8);
	CHECK(tkip_installs>=2&&tkip_installed.keyidx==1&&!tkip_installed.pairwise&&
		tkip_installed.keylen==32&&!memcmp(tkip_installed.key,expected,32));
	CHECK(local->keys[2].valid&&local->keys[2].offloaded&&
		local->keys[2].conf.cipher==WLAN_CIPHER_SUITE_TKIP);
	CHECK(local->keys[0].valid&&local->keys[0].conf.cipher==WLAN_CIPHER_SUITE_CCMP);
	/* A replayed TSC is dropped without a report. */
	uint64_t tsc=local->keys[2].hw_rx_pn[16];
	CHECK(!tkip_mic_failure(hw,tsc)&&!peer->mic_reports&&!d->mic_failure_ms);
	/* One before the group key is installed has no TSC to check, but still counts. */
	local->keys[2].valid=false;
	CHECK(!tkip_mic_failure(hw,0));
	CHECK(!wireless_event(bus,"MichaelMicFailure",0));
	CHECK(!selftest_wait_completion(&peer->mic_report_done)&&peer->mic_reports==1&&
		d->mic_failure_ms&&local->keys[2].hw_rx_pn[16]==tsc);
	local->keys[2].valid=true;
	d->mic_failure_ms=0;
	peer->mic_reports=0;
	/* A forged M1 must neither pause the countermeasures nor replace the PTK that signs reports. */
	CHECK(!wireless_peer_forge_m1(peer));
	CHECK(!selftest_wait_completion(&peer->late_m2_done)&&peer->late_m2==1);
	/* The link stays READY under the old PTK, so the AP can still rekey the group. */
	completion_init(&peer->group_done,"hwsim-group");
	CHECK(!wireless_peer_group_rekey(peer));
	CHECK(!selftest_wait_completion(&peer->group_done));
	CHECK(d->authorized&&local->keys[2].conf.cipher==WLAN_CIPHER_SUITE_TKIP);
	/* A genuine PTK rekey below the forged counter completes, with M4 under the old TK. */
	completion_init(&peer->rekey_done,"hwsim-ptk-rekey");
	CHECK(!wireless_peer_ptk_rekey(peer));
	CHECK(!selftest_wait_completion(&peer->rekey_done)&&peer->ptk_rekeys==1);
	/* A group rekey after it shows the station finished M3 and uses the new TK. */
	completion_init(&peer->group_done,"hwsim-group");
	CHECK(!wireless_peer_group_rekey(peer));
	CHECK(!selftest_wait_completion(&peer->group_done));
	CHECK(!memcmp(local->keys[0].conf.key,peer->key.conf.key,16));
	/* An M3 resent with a higher counter after a lost M4 is answered again, keys unchanged. */
	completion_init(&peer->handshake_retry_done,"hwsim-handshake-retry");
	unsigned retries=peer->msg4_retries;
	CHECK(!wireless_peer_resend_m3(peer));
	CHECK(!selftest_wait_completion(&peer->handshake_retry_done)&&peer->msg4_retries==retries+1);
	CHECK(!memcmp(local->keys[0].conf.key,peer->key.conf.key,16));
	/* One failure is reported and the link stays. */
	CHECK(!tkip_mic_failure(hw,tsc+1));
	CHECK(!wireless_event(bus,"MichaelMicFailure",0));
	CHECK(!selftest_wait_completion(&peer->mic_report_done));
	CHECK(peer->mic_reports==1&&d->authorized&&local->keys[2].hw_rx_pn[16]==tsc+1);
	/* Replaying that failed frame is not counted again. */
	uint64_t first=d->mic_failure_ms;
	CHECK(!tkip_mic_failure(hw,tsc+1)&&peer->mic_reports==1&&d->mic_failure_ms==first);
	/* A second within 60 s is reported, then the link drops and TKIP is blocked. */
	CHECK(!tkip_mic_failure(hw,tsc+2));
	/* A third must not postpone the disconnect or add a report. */
	(void)tkip_mic_failure(hw,tsc+3);
	CHECK(!wireless_event(bus,"MichaelMicFailure",0));
	CHECK(!wireless_event(bus,"Disconnected",14));
	CHECK(!selftest_wait_completion(&peer->mic_report_done)&&peer->mic_reports==2);
	CHECK(!d->authorized&&d->tkip_blocked_ms>timer_read_milliseconds());
	psk_connect_args(&w);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"ConnectFailed",ENOENT));
	/* Countermeasures leave CCMP group networks alone. */
	peer->tkip=0;
	psk_connect_args(&w);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"Connected",0));
	CHECK(!wireless_call(bus,d->path,"Disconnect",NULL));
	CHECK(!wireless_event(bus,"Disconnected",3));
	d->tkip_blocked_ms=d->mic_failure_ms=0;
	/* TKIP never protects unicast, and never coexists with required PMF. */
	peer->tkip=2;
	psk_connect_args(&w);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"ConnectFailed",ENOENT));
	peer->tkip=3;
	psk_connect_args(&w);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"ConnectFailed",ENOENT));
	result=0;
out:
	peer->tkip=0;
	crypto_memzero(expected,sizeof(expected));
	crypto_memzero(&tkip_installed,sizeof(tkip_installed));
	ipcbus_writer_fini(&w);
	return result;
}

/* Replacing an offloaded PTK flushes the driver first, so queued frames keep the old TK. */
static __attribute__((noinline)) int ptk_replace_flush_test(struct ieee80211_hw*hw){
	struct ieee80211_local*l=hw_to_local(hw);
	static const uint8_t first[16]={1},second[16]={2};
	struct key_params a={.cipher=WLAN_CIPHER_SUITE_CCMP,.key=first,.key_len=16};
	struct key_params b={.cipher=WLAN_CIPHER_SUITE_CCMP,.key=second,.key_len=16};
	int result=EIO;
	offload_ccmp=true;
	flushes=0;
	CHECK(!l->keys[0].valid);
	CHECK(!mac80211_config_ops.add_key(hw->wiphy,&l->wdev,0,true,&a)&&!flushes&&l->keys[0].offloaded);
	CHECK(!mac80211_config_ops.add_key(hw->wiphy,&l->wdev,0,true,&a)&&!flushes);
	CHECK(!mac80211_config_ops.add_key(hw->wiphy,&l->wdev,0,true,&b)&&flushes==1);
	/* A flush that times out keeps the old PTK rather than risk the queued frames. */
	flush_result=ETIMEDOUT;
	CHECK(mac80211_config_ops.add_key(hw->wiphy,&l->wdev,0,true,&a)==ETIMEDOUT&&flushes==2);
	CHECK(l->keys[0].valid&&!memcmp(l->keys[0].conf.key,second,16));
	result=0;
out:
	flush_result=0;
	(void)mac80211_config_ops.del_key(hw->wiphy,&l->wdev,0,true);
	offload_ccmp=false;
	return result;
}

static int wireless_selftest(void){
	static const uint8_t addr[]={2,0,0,0,0,2};
	struct wireless_peer*peer=NULL;
	struct ieee80211_hw*hw=NULL;
	struct ieee80211_ops ops;
	rfkill radio={.name="wireless-selftest",.dev=&link_device,
		.type=RFKILL_TYPE_WLAN,.ops=&link_ops};
	ipcbus_kconn*bus=NULL,*other=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_writer w;
	struct wireless_rx_test rx={0};
	net_packet_handler handler={.protocol=0x88b5,.receive=wireless_receive,.private=&rx};
	char wlan_path[64],phy_path[64],interface_link[128],interface_again[128];
	char device_link[192],radio_link[RFKILL_IPCBUS_PATH_MAX];
	char radio_path[RFKILL_IPCBUS_PATH_MAX];
	uint64_t property[64];
	size_t property_len;
	int64_t instance;
	bool radio_registered=false;
	uint8_t packet[18]={0};
	int result=EIO;
	checks=failures=0;
	ipcbus_writer_init(&w,NULL,0);
	completion_init(&rx.done,"wireless-rx");
	strlcpy(link_device.id,"wireless-selftest",sizeof(link_device.id));
	link_device.bus_instance=11;
	CHECK((peer=wireless_peer_create()));
	CHECK((hw=mac80211_hwsim_create(addr)));
	struct ieee80211_local*local=hw_to_local(hw);
	ops=*local->ops,ops.prepare_peer=prepare_peer,ops.bss_info_changed=bss_changed,ops.set_country=country_request;
	ops.conf_tx=conf_tx;
	ops.set_indoor=indoor_request;
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	local->ops=&ops;
	mutex_unlock(&hw->wiphy->lock);
	prepared=detached=0,fail_prepare=fail_assoc=false;
	hw->wiphy->dev=&link_device;
	hw->wiphy->radio=&radio;
	CHECK(!rfkill_register(&radio));
	radio_registered=true;
	struct wireless_dev*d=hw->wiphy->wdev;
	strlcpy(wlan_path,d->path,sizeof(wlan_path));
	snprintf(phy_path,sizeof(phy_path),"/kernel/wireless/%s",
		hw->wiphy->name);
	CHECK(link_string(wlan_path,"Device",device_link,sizeof(device_link))&&
		!strcmp(device_link,"/kernel/device/wireless-selftest")&&
		link_string(phy_path,"Device",device_link,sizeof(device_link))&&
		!strcmp(device_link,"/kernel/device/wireless-selftest"));
	CHECK(link_int(wlan_path,"Instance",&instance)&&
		instance==(int64_t)hw->wiphy->index+1&&
		link_int(phy_path,"Instance",&instance)&&
		instance==(int64_t)hw->wiphy->index+1);
	CHECK(link_string(wlan_path,"NetworkInterface",interface_link,
		sizeof(interface_link))&&
		!strncmp(interface_link,"/kernel/network/Links/l",23));
	CHECK(link_string(phy_path,"NetworkInterface",interface_again,
		sizeof(interface_again))&&!strcmp(interface_link,interface_again));
	CHECK(link_string(wlan_path,"Rfkill",radio_link,sizeof(radio_link))&&
		!rfkill_ipcbus_path(&radio,radio_path,sizeof(radio_path))&&
		!strcmp(radio_link,radio_path));
	CHECK(!netdev_set_name(d->netdev,"wlan-renamed"));
	CHECK(link_string(wlan_path,"NetworkInterface",interface_again,
		sizeof(interface_again))&&!strcmp(interface_link,interface_again));
	CHECK(!ipcbus_kconn_create(65536,&bus));
	CHECK(!ipcbus_kconn_create(65536,&other));
	CHECK(!ipcbus_kconn_subscribe(bus,d->path,"Events",1,&sub));
	CHECK(!wireless_call(bus,d->path,"Claim",NULL));
	CHECK(wireless_call(other,d->path,"Claim",NULL)==EBUSY);
	CHECK(wireless_call(other,d->path,"Scan",NULL)==EACCES);
	CHECK(!regulatory_test(hw,bus,other));
	CHECK(!wireless_call(bus,d->path,"Scan",NULL));
	CHECK(hw->wiphy->scan_req.active&&hw->wiphy->scan_req.n_channels==4);
	CHECK(wireless_call(bus,d->path,"Scan",NULL)==EBUSY);
	CHECK(!wireless_event(bus,"ScanDone",0));
	CHECK(__atomic_load_n(&peer->probes,__ATOMIC_RELAXED)>0);
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	bool found=hw->wiphy->n_bss==1&&hw->wiphy->bss[0].ssid_len==9&&
		!memcmp(hw->wiphy->bss[0].ssid,"aux-hwsim",9)&&hw->wiphy->bss[0].signal==-3000;
	mutex_unlock(&hw->wiphy->lock);
	CHECK(found);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"frequencies");ipcbus_write_array_begin(&w);
	ipcbus_write_int(&w,2484);ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	unsigned probes=__atomic_load_n(&peer->probes,__ATOMIC_RELAXED);
	CHECK(!wireless_call(bus,d->path,"Scan",&w));
	CHECK(!wireless_event(bus,"ScanDone",0));
	CHECK(__atomic_load_n(&peer->probes,__ATOMIC_RELAXED)==probes);
	wireless_bss_args(&w,peer->addr);
	fail_prepare=true;
	CHECK(wireless_call(bus,d->path,"Connect",&w)==EIO);
	CHECK(prepared==1&&!peer->auths&&d->state==CFG80211_IDLE);
	fail_prepare=false;
	peer->assoc_capability=0x0421;
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"Authenticate",0));
	CHECK(!wireless_event(bus,"Associate",0));
	CHECK(assoc_capability==0x0421&&local->vif.assoc_capability==0x0421);
	CHECK(!assoc_wme&&!wmm_configured&&!peer->wmm_requested);
	CHECK(d->bss.capability!=assoc_capability);
	CHECK(__atomic_load_n(&peer->auths,__ATOMIC_RELAXED)==1&&__atomic_load_n(&peer->assocs,__ATOMIC_RELAXED)==1);
	CHECK(!net_packet_handler_register(&handler));
	memcpy(packet,peer->addr,6);memcpy(packet+6,addr,6);
	packet[12]=0x88;packet[13]=0xb5;memcpy(packet+14,"wifi",4);
	CHECK(!netdev_xmit(d->netdev,packet,sizeof(packet)));
	CHECK(!selftest_wait_completion(&rx.done)&&rx.count==1&&!rx.bad);
	CHECK(__atomic_load_n(&peer->data,__ATOMIC_RELAXED)>0);
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"authorized");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(bus,d->path,"SetStation",&w));
	CHECK(netdev_xmit(d->netdev,packet,sizeof(packet))==EACCES);
	packet[13]=0x8e;
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"frame");ipcbus_write_blob(&w,packet,sizeof(packet));
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(bus,d->path,"ControlPortTx",&w));
	CHECK(!wireless_event(bus,"ControlPortRx",0));
	CHECK(!unprotected_receive_test(hw,bus));
	CHECK(!wireless_call(bus,d->path,"Disconnect",NULL));
	CHECK(!wireless_event(bus,"Disconnected",3));
	peer->wmm=true;
	CHECK(!wireless_call(bus,d->path,"Scan",NULL));
	CHECK(!wireless_event(bus,"ScanDone",0));
	wireless_bss_args(&w,peer->addr);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"Associate",0));
	CHECK(peer->wmm_requested&&assoc_wme&&wmm_configured==1);
	CHECK(local->vif.wme&&local->vif.tx_conf[IEEE80211_AC_VI].cw_min==7);
	unsigned received=rx.count;
	packet[13]=0xb5;
	CHECK(!netdev_xmit(d->netdev,packet,sizeof(packet)));
	CHECK(!selftest_wait_completion(&rx.done)&&rx.count==received+1&&!rx.bad);
	rx.count=received;
	CHECK(!wireless_call(bus,d->path,"Disconnect",NULL));
	CHECK(!wireless_event(bus,"Disconnected",3));
	CHECK(!local->vif.wme);
	__atomic_store_n(&peer->reject_auth,true,__ATOMIC_RELAXED);
	wireless_bss_args(&w,peer->addr);
	CHECK(!wireless_call(bus,d->path,"Authenticate",&w));
	CHECK(!wireless_event(bus,"Authenticate",13));
	__atomic_store_n(&peer->reject_auth,false,__ATOMIC_RELAXED);
	__atomic_store_n(&peer->ignore_auth,true,__ATOMIC_RELAXED);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"Timeout",ETIMEDOUT));
	__atomic_store_n(&peer->ignore_auth,false,__ATOMIC_RELAXED);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"Associate",0));
	ipcbus_ksub_destroy(sub);sub=NULL;
	ipcbus_kconn_destroy(bus);bus=NULL;
	CHECK(!wireless_call(other,d->path,"Claim",NULL));
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	bool idle=d->state==CFG80211_IDLE&&!d->authorized;
	mutex_unlock(&hw->wiphy->lock);
	CHECK(idle);
	CHECK(!wireless_call(other,d->path,"Scan",NULL));
	mac80211_hwsim_destroy(hw);hw=NULL;
	CHECK(ipcbus_kproperty_get(wlan_path,"Device",property,
		sizeof(property),&property_len,NULL)==ENOENT&&
		ipcbus_kproperty_get(wlan_path,"NetworkInterface",property,
		sizeof(property),&property_len,NULL)==ENOENT&&
		ipcbus_kproperty_get(wlan_path,"Rfkill",property,
		sizeof(property),&property_len,NULL)==ENOENT);
	wireless_peer_destroy(peer);peer=NULL;
	CHECK((peer=wireless_peer_create()));
	peer->privacy=true;
	peer->key=(struct ieee80211_key){.valid=true,.conf={
		.cipher=WLAN_CIPHER_SUITE_CCMP,.keylen=16,.pairwise=true,
	}};
	CHECK((hw=mac80211_hwsim_create(addr)));
	d=hw->wiphy->wdev;
	local=hw_to_local(hw);
	ops=*local->ops,ops.prepare_peer=prepare_peer,ops.bss_info_changed=bss_changed;
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	local->ops=&ops;
	mutex_unlock(&hw->wiphy->lock);
	hw->wiphy->dev=&link_device;
	hw->wiphy->radio=&radio;
	strlcpy(wlan_path,d->path,sizeof(wlan_path));
	snprintf(phy_path,sizeof(phy_path),"/kernel/wireless/%s",
		hw->wiphy->name);
	CHECK(!wireless_call(other,d->path,"Claim",NULL));
	CHECK(!ipcbus_kconn_subscribe(other,d->path,"Events",2,&sub));
	CHECK(!wireless_call(other,d->path,"Scan",NULL));
	CHECK(!wireless_event(other,"ScanDone",0));
	wireless_bss_args(&w,peer->addr);
	CHECK(wireless_call(other,d->path,"Connect",&w)==EOPNOTSUPP);
	CHECK(!wireless_call(other,d->path,"Authenticate",&w));
	CHECK(!wireless_event(other,"Authenticate",0));
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"bssid");ipcbus_write_blob(&w,peer->addr,6);
	ipcbus_write_key(&w,"frequency");ipcbus_write_int(&w,2412);
	ipcbus_write_key(&w,"privacy");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(other,d->path,"Associate",&w));
	CHECK(!wireless_event(other,"Associate",0));
	packet[13]=0xb5;
	CHECK(netdev_xmit(d->netdev,packet,sizeof(packet))==EACCES);
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"index");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"cipher");ipcbus_write_int(&w,WLAN_CIPHER_SUITE_CCMP);
	ipcbus_write_key(&w,"pairwise");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"key");ipcbus_write_blob(&w,peer->key.conf.key,16);
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(other,d->path,"NewKey",&w));
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"authorized");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(other,d->path,"SetStation",&w));
	CHECK(!netdev_xmit(d->netdev,packet,sizeof(packet)));
	CHECK(!selftest_wait_completion(&rx.done)&&rx.count==2&&!rx.bad);
	struct ieee80211_local*l=hw_to_local(hw);
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	uint64_t tx_before=l->keys[0].tx_pn,rx_before=l->keys[0].rx_pn;
	mutex_unlock(&hw->wiphy->lock);
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"index");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"cipher");ipcbus_write_int(&w,WLAN_CIPHER_SUITE_CCMP);
	ipcbus_write_key(&w,"pairwise");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"key");ipcbus_write_blob(&w,peer->key.conf.key,16);
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(other,d->path,"NewKey",&w));
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	bool preserved=l->keys[0].tx_pn>=tx_before&&l->keys[0].rx_pn>=rx_before;
	mutex_unlock(&hw->wiphy->lock);
	CHECK(preserved);
	CHECK(!netdev_xmit(d->netdev,packet,sizeof(packet)));
	CHECK(!selftest_wait_completion(&rx.done)&&rx.count==3&&!rx.bad);
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	bool counted=l->keys[0].tx_pn>tx_before&&l->keys[0].rx_pn>rx_before;
	mutex_unlock(&hw->wiphy->lock);
	CHECK(counted);
	CHECK(!protected_receive_test(hw,&rx));
	CHECK(!stripped_receive_test(hw,&rx));
	CHECK(!wireless_call(other,d->path,"DelKey",&w));
	CHECK(netdev_xmit(d->netdev,packet,sizeof(packet))==EACCES);
	CHECK(!wireless_call(other,d->path,"Disconnect",NULL));
	__atomic_store_n(&peer->ignore_assoc,true,__ATOMIC_RELAXED);
	wireless_bss_args(&w,peer->addr);
	CHECK(!wireless_call(other,d->path,"Authenticate",&w));
	CHECK(!wireless_event(other,"Authenticate",0));
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"bssid");ipcbus_write_blob(&w,peer->addr,6);
	ipcbus_write_key(&w,"frequency");ipcbus_write_int(&w,2412);
	ipcbus_write_key(&w,"privacy");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	CHECK(!wireless_call(other,d->path,"Associate",&w));
	CHECK(!wireless_event(other,"Timeout",ETIMEDOUT));
	wireless_peer_destroy(peer);peer=NULL;
	CHECK((peer=wireless_peer_create()));
	CHECK(!wireless_call(other,d->path,"Scan",NULL));
	CHECK(!wireless_event(other,"ScanDone",0));
	wireless_bss_args(&w,peer->addr);
	CHECK(!wireless_call(other,d->path,"Connect",&w));
	CHECK(!wireless_event(other,"Associate",0));
	CHECK(!wireless_call(other,d->path,"Disconnect",NULL));
	CHECK(!wireless_event(other,"Disconnected",3));
	fail_assoc=true;
	unsigned before=detached;
	CHECK(!wireless_call(other,d->path,"Connect",&w));
	CHECK(!wireless_event(other,"Timeout",ETIMEDOUT));
	CHECK(!local->vif.assoc&&d->state!=CFG80211_ASSOCIATED&&detached>before);
	CHECK(netdev_xmit(d->netdev,packet,sizeof(packet))!=0);
	fail_assoc=false;
	CHECK(!wireless_call(other,d->path,"Disconnect",NULL));
	const int64_t frequencies[]={0,UINT64_C(0x100000000),2484,5180,2412};
	for(unsigned i=0;i<ARRAY_SIZE(frequencies);i++){
		ipcbus_writer_reset(&w);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"ssid");ipcbus_write_string(&w,"aux-hwsim");
		ipcbus_write_key(&w,"security");ipcbus_write_string(&w,"open");
		ipcbus_write_key(&w,"reconnect");ipcbus_write_bool(&w,false);
		ipcbus_write_key(&w,"frequency");ipcbus_write_int(&w,frequencies[i]);
		ipcbus_write_map_end(&w);
		int expected=i<2?EINVAL:i<4?EACCES:0;
		CHECK(wireless_call(other,d->path,"Connect",&w)==expected);
	}
	CHECK(!wireless_event(other,"Connected",0));
	CHECK(hw->wiphy->scan_req.n_channels==1&&hw->wiphy->scan_req.freqs[0]==2412&&
		d->authorized&&d->bss.freq==2412);
	CHECK(!wireless_call(other,d->path,"Disconnect",NULL));
	wireless_peer_destroy(peer);peer=NULL;
	if(hw){mac80211_hwsim_destroy(hw);hw=NULL;}
	CHECK((peer=wireless_peer_create_secure()));
	CHECK((hw=mac80211_hwsim_create(addr)));
	d=hw->wiphy->wdev;
	local=hw_to_local(hw);
	hw->wiphy->dev=&link_device;
	hw->wiphy->radio=&radio;
	strlcpy(wlan_path,d->path,sizeof(wlan_path));
	snprintf(phy_path,sizeof(phy_path),"/kernel/wireless/%s",
		hw->wiphy->name);
	ops=*local->ops,ops.prepare_peer=prepare_peer,ops.bss_info_changed=bss_changed;
	ops.set_key=tkip_set_key;
	ops.flush=count_flush;
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	local->ops=&ops;
	mutex_unlock(&hw->wiphy->lock);
	CHECK(!wireless_call(other,d->path,"Claim",NULL));
	CHECK(!wireless_call(other,d->path,"Scan",NULL));
	CHECK(!wireless_event(other,"ScanDone",0));
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ssid");ipcbus_write_string(&w,"aux-hwsim");
	ipcbus_write_key(&w,"security");ipcbus_write_string(&w,"psk");
	ipcbus_write_key(&w,"frequency");ipcbus_write_int(&w,2412);
	ipcbus_write_key(&w,"reconnect");ipcbus_write_bool(&w,false);
	ipcbus_write_key(&w,"credential");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"passphrase");
	ipcbus_write_key(&w,"value");ipcbus_write_blob(&w,"password",8);
	ipcbus_write_map_end(&w);ipcbus_write_map_end(&w);
	fail_prepare=true;
	CHECK(!wireless_call(other,d->path,"Connect",&w));
	CHECK(!wireless_event(other,"ConnectFailed",EIO));
	CHECK(d->state==CFG80211_IDLE&&!d->authorized);
	fail_prepare=false;
	CHECK(!wireless_call(other,d->path,"Connect",&w));
	CHECK(!wireless_event(other,"Connected",0));
	CHECK(!selftest_wait_completion(&peer->handshake_done));
	CHECK(!selftest_wait_completion(&peer->handshake_retry_done));
	CHECK(peer->handshake&&!peer->msg4_protected&&d->authorized);
	CHECK(peer->msg4_retries&&!peer->msg4_retry_protected);
	CHECK(!wireless_call(other,d->path,"Disconnect",NULL));
	CHECK(!wireless_event(other,"Disconnected",3));
	CHECK(!tkip_group_test(hw,peer,other));
	CHECK(!ptk_replace_flush_test(hw));
	CHECK(!rfkill_unregister(&radio));
	radio_registered=false;
	CHECK(link_null(wlan_path,"Rfkill")&&link_null(phy_path,"Rfkill"));
	result=0;
out:
	if(handler.registered)net_packet_handler_unregister(&handler);
	if(sub)ipcbus_ksub_destroy(sub);
	if(bus)ipcbus_kconn_destroy(bus);
	if(other)ipcbus_kconn_destroy(other);
	if(radio_registered)rfkill_unregister(&radio);
	if(hw)mac80211_hwsim_destroy(hw);
	wireless_peer_destroy(peer);
	ipcbus_writer_fini(&w);
	log_info("wireless self test done: %u passed, %u failed",checks-failures,failures);
	return result;
}

REGISTER_DRIVER_SELFTEST(wireless,"wireless","cfg80211/mac80211 hwsim self test",wireless_selftest,SELFTEST_DEFAULT);
