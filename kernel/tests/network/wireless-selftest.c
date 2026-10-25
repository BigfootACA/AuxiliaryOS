/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "wireless-test"
#include"wireless-peer.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>

static unsigned checks,failures;
#define CHECK(_expr) do{checks++;if(!(_expr)){log_error("wireless check line %u: %s",__LINE__,#_expr);failures++;goto out;}}while(0)

static int wireless_call(ipcbus_kconn*bus,const char*path,const char*method,ipcbus_writer*w){
	const void*data=NULL;
	size_t len=0,reply_len=0;
	uint64_t reply[32];
	int r,status=0;
	if(w&&(r=ipcbus_writer_finish(w,&data,&len)))return r;
	r=ipcbus_kconn_call(bus,path,method,data,len,reply,sizeof(reply),&reply_len,&status,1000);
	return r?r:status;
}

static int wireless_event(ipcbus_kconn*bus,const char*type,int expected){
	uint64_t deadline=timer_read_milliseconds()+2500;
	for(;;){
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)return ETIMEDOUT;
		struct ipcbus_recv_ent ent;
		size_t count=0;
		int r=ipcbus_kconn_recv(bus,NULL,0,&ent,1,deadline-now,&count);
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

static int wireless_selftest(void){
	static const uint8_t addr[]={2,0,0,0,0,2};
	struct wireless_peer*peer=NULL;
	struct ieee80211_hw*hw=NULL;
	ipcbus_kconn*bus=NULL,*other=NULL;
	ipcbus_ksub*sub=NULL;
	ipcbus_writer w;
	struct wireless_rx_test rx={0};
	net_packet_handler handler={.protocol=0x88b5,.receive=wireless_receive,.private=&rx};
	uint8_t packet[18]={0};
	int result=EIO;
	checks=failures=0;
	ipcbus_writer_init(&w,NULL,0);
	completion_init(&rx.done,"wireless-rx");
	CHECK((peer=wireless_peer_create()));
	CHECK((hw=mac80211_hwsim_create(addr)));
	struct wireless_dev*d=hw->wiphy->wdev;
	CHECK(!ipcbus_kconn_create(65536,&bus));
	CHECK(!ipcbus_kconn_create(65536,&other));
	CHECK(!ipcbus_kconn_subscribe(bus,d->path,"Events",1,&sub));
	CHECK(!wireless_call(bus,d->path,"Claim",NULL));
	CHECK(wireless_call(other,d->path,"Claim",NULL)==EBUSY);
	CHECK(wireless_call(other,d->path,"Scan",NULL)==EACCES);
	CHECK(!wireless_call(bus,d->path,"Scan",NULL));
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
	CHECK(wireless_call(bus,d->path,"Scan",&w)==EACCES);
	wireless_bss_args(&w,peer->addr);
	CHECK(!wireless_call(bus,d->path,"Connect",&w));
	CHECK(!wireless_event(bus,"Authenticate",0));
	CHECK(!wireless_event(bus,"Associate",0));
	CHECK(__atomic_load_n(&peer->auths,__ATOMIC_RELAXED)==1&&__atomic_load_n(&peer->assocs,__ATOMIC_RELAXED)==1);
	CHECK(!net_packet_handler_register(&handler));
	memcpy(packet,peer->addr,6);memcpy(packet+6,addr,6);
	packet[12]=0x88;packet[13]=0xb5;memcpy(packet+14,"wifi",4);
	CHECK(!netdev_xmit(d->netdev,packet,sizeof(packet)));
	CHECK(!wait_for_completion_timeout(&rx.done,1000)&&rx.count==1&&!rx.bad);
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
	CHECK(!wireless_call(bus,d->path,"Disconnect",NULL));
	CHECK(!wireless_event(bus,"Disconnected",3));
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
	wireless_peer_destroy(peer);peer=NULL;
	CHECK((peer=wireless_peer_create()));
	peer->privacy=true;
	peer->key=(struct ieee80211_key){.valid=true,.conf={
		.cipher=WLAN_CIPHER_SUITE_CCMP,.keylen=16,.pairwise=true,
	}};
	CHECK((hw=mac80211_hwsim_create(addr)));
	d=hw->wiphy->wdev;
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
	CHECK(!wait_for_completion_timeout(&rx.done,1000)&&rx.count==2&&!rx.bad);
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
	CHECK(!wait_for_completion_timeout(&rx.done,1000)&&rx.count==3&&!rx.bad);
	mutex_lock_uninterruptible(&hw->wiphy->lock);
	bool counted=l->keys[0].tx_pn>tx_before&&l->keys[0].rx_pn>rx_before;
	mutex_unlock(&hw->wiphy->lock);
	CHECK(counted);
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
	result=0;
out:
	if(handler.registered)net_packet_handler_unregister(&handler);
	if(sub)ipcbus_ksub_destroy(sub);
	if(bus)ipcbus_kconn_destroy(bus);
	if(other)ipcbus_kconn_destroy(other);
	if(hw)mac80211_hwsim_destroy(hw);
	wireless_peer_destroy(peer);
	ipcbus_writer_fini(&w);
	log_info("wireless self test done: %u passed, %u failed",checks-failures,failures);
	return result;
}

REGISTER_DRIVER_SELFTEST(wireless,"wireless","cfg80211/mac80211 hwsim self test",wireless_selftest,SELFTEST_DEFAULT);
