/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/ns/capable.h>
#include<kernel/mm/shmem.h>
#include<kernel/time/timer.h>
#include<kernel/crypt/crypto.h>
#include<kernel/core/driver.h>
#include<kernel/ipc/kobject-bus.h>
#include <kernel/ns/capable.h>
#include<kernel/radio/rfkill.h>
#include"core.h"
#include<stdio.h>

#define WIRELESS_DEVICE_PATH_MAX 192U
#define WIRELESS_LINK_PATH_MAX 128U

static int cfg80211_reply(ipcbus_kcall*call,ipcbus_writer*w){
	const void*data;
	size_t len;
	int r=ipcbus_writer_finish(w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	return r;
}

static void cfg80211_state_value(struct wireless_dev*d,ipcbus_writer*w){
	static const char*states[]={"idle","authenticating","authenticated","associating","associated"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"sequence");ipcbus_write_int(w,d->sequence);
	ipcbus_write_key(w,"state");ipcbus_write_string(w,states[d->state]);
	ipcbus_write_key(w,"authorized");ipcbus_write_bool(w,d->authorized);
	ipcbus_write_key(w,"claimed");ipcbus_write_bool(w,d->owner!=0);
	ipcbus_write_key(w,"scanning");ipcbus_write_bool(w,d->wiphy->scanning);
	ipcbus_write_key(w,"scan_cookie");ipcbus_write_int(w,d->wiphy->scan_cookie);
	ipcbus_write_key(w,"scan_generation");ipcbus_write_int(w,d->wiphy->scan_generation);
	ipcbus_write_key(w,"country");ipcbus_write_stringn(w,(const char*)d->wiphy->country,2);
	ipcbus_write_key(w,"indoor");ipcbus_write_bool(w,d->wiphy->indoor);
	ipcbus_write_key(w,"requested_country");ipcbus_write_stringn(w,(const char*)d->wiphy->requested_country,2);
	ipcbus_write_key(w,"regulatory_pending");ipcbus_write_bool(w,d->wiphy->reg_pending);
	ipcbus_write_key(w,"regulatory_status");ipcbus_write_int(w,d->wiphy->reg_status);
	ipcbus_write_key(w,"regulatory_generation");ipcbus_write_int(w,d->wiphy->reg_generation);
	ipcbus_write_key(w,"ifname");ipcbus_write_string(w,d->netdev->name);
	ipcbus_write_key(w,"address");ipcbus_write_blob(w,d->netdev->dev_addr,6);
	ipcbus_write_key(w,"bssid");ipcbus_write_blob(w,d->bss.bssid,6);
	ipcbus_write_key(w,"frequency");ipcbus_write_int(w,d->bss.freq);
	cfg80211_rsn_status(d,w);
	ipcbus_write_map_end(w);
}

void cfg80211_update_state(struct wireless_dev*d){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!d->state_prop)return;
	ipcbus_writer_init(&w,NULL,0);
	cfg80211_state_value(d,&w);
	if(!ipcbus_writer_finish(&w,&data,&len))ipcbus_kproperty_set(d->state_prop,data,len);
	ipcbus_writer_fini(&w);
}

#ifdef CONFIG_FULL_SELFTEST
static struct wiphy*drop_scan_event;
void cfg80211_test_drop_scan_event(struct wiphy*wiphy){
	__atomic_store_n(&drop_scan_event,wiphy,__ATOMIC_RELEASE);
}
#endif

void cfg80211_event(struct wireless_dev*d,const char*type,int status,const void*frame,size_t len,bool private){
	ipcbus_writer w;
	const void*data;
	size_t size;
	d->sequence++;
	cfg80211_update_state(d);
	#ifdef CONFIG_FULL_SELFTEST
	if(!strcmp(type,"ScanDone")&&__atomic_load_n(&drop_scan_event,__ATOMIC_ACQUIRE)==d->wiphy)return;
	#endif
	if(!d->events||(private&&!d->owner))return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");ipcbus_write_int(&w,d->sequence);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,type);
	ipcbus_write_key(&w,"status");ipcbus_write_int(&w,status);
	ipcbus_write_key(&w,"scan_cookie");ipcbus_write_int(&w,d->wiphy->scan_cookie);
	if(frame){ipcbus_write_key(&w,"frame");ipcbus_write_blob(&w,frame,len);}
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&size))
		ipcbus_kchannel_send_to(d->events,private?d->owner:0,data,size);
	ipcbus_writer_fini(&w);
}

static void cfg80211_owner_gone(uint64_t bus,void*priv){
	struct wireless_dev*d=priv;
	ipcbus_kwatch*watch=NULL;
	mutex_lock_uninterruptible(&d->wiphy->lock);
	if(d->owner==bus){
		watch=d->watch;
		d->watch=NULL;
		d->owner=0;
		cfg80211_rsn_stop(d);
		if(d->wiphy->scanning&&d->wiphy->ops->abort_scan)d->wiphy->ops->abort_scan(d->wiphy);
		if(d->wiphy->ops->disconnect)d->wiphy->ops->disconnect(d->wiphy,d,3);
		cfg80211_update_state(d);
	}
	mutex_unlock(&d->wiphy->lock);
	ipcbus_kwatch_cancel(watch);
}

static bool cfg80211_arg_int(ipcbus_view req,const char*key,int64_t min,int64_t max,int64_t*out){
	return ipcbus_view_int(ipcbus_view_get(req,key),out)&&*out>=min&&*out<=max;
}

static struct cfg80211_bss*cfg80211_arg_bss(struct wiphy*p,ipcbus_view req){
	size_t len=0;
	int64_t freq;
	const uint8_t*addr=ipcbus_view_blob(ipcbus_view_get(req,"bssid"),&len);
	if(!addr||len!=6||!cfg80211_arg_int(req,"frequency",1,100000,&freq))return NULL;
	return cfg80211_get_bss(p,addr,freq);
}

static int cfg80211_bus_scan(struct wiphy*p,ipcbus_view req){
	struct cfg80211_scan_request scan={.active=true};
	ipcbus_view v=ipcbus_view_get(req,"ssid");
	size_t len=0;
	const void*ssid=ipcbus_view_blob(v,&len);
	if(!ssid)ssid=ipcbus_view_string(v,&len);
	if(v.at&&(!ssid||len>IEEE80211_MAX_SSID_LEN))return EINVAL;
	if(ssid)memcpy(scan.ssid,ssid,scan.ssid_len=len);
	v=ipcbus_view_get(req,"active");
	if(v.at&&!ipcbus_view_bool(v,&scan.active))return EINVAL;
	v=ipcbus_view_get(req,"frequencies");
	if(v.at){
		if(ipcbus_view_type(v)!=IPCBUS_TYPE_ARRAY)return EINVAL;
		scan.n_channels=ipcbus_view_count(v);
		if(!scan.n_channels||scan.n_channels>CFG80211_MAX_CHANNELS)return EINVAL;
		for(size_t i=0;i<scan.n_channels;i++){
			int64_t freq;
			if(!ipcbus_view_int(ipcbus_view_at(v,i),&freq)||freq<=0||freq>100000)return EINVAL;
			scan.freqs[i]=freq;
		}
	}else for(size_t i=0;i<p->n_channels;i++){
		if(!(p->channels[i].flags&IEEE80211_CHAN_DISABLED))
			scan.freqs[scan.n_channels++]=p->channels[i].center_freq;
	}
	return cfg80211_start_scan(p,&scan);
}

static int cfg80211_scan_results(struct wiphy*p,ipcbus_kcall*call){
	ipcbus_writer w;
	const void*data;
	size_t len;
	file*fo=NULL;
	shmem_kmapping*map=NULL;
	void*addr;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<p->n_bss;i++)
		if(timer_read_milliseconds()-p->bss[i].seen<30000)cfg80211_write_bss(&w,&p->bss[i]);
	ipcbus_write_array_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&len)))goto out;
	if((r=shmem_file_create("wireless-scan",len,FILE_READ|FILE_WRITE,&fo)))goto out;
	shmem_allow_sealing(fo);
	if((r=shmem_add_seals(fo,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL)))goto out;
	if((r=shmem_kmap(fo,0,len,true,&map,&addr)))goto out;
	memcpy(addr,data,len);
	shmem_kunmap(map);
	map=NULL;
	ipcbus_writer_reset(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,p->scan_generation);
	ipcbus_write_key(&w,"results");ipcbus_write_shm(&w,0,0,len,false);
	ipcbus_write_map_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply_files(call,data,len,&fo,1);
out:
	if(map)shmem_kunmap(map);
	if(fo)file_unref(fo);
	ipcbus_writer_fini(&w);
	return r;
}

enum cfg80211_bus_op{
	BUS_CLAIM,BUS_RELEASE,BUS_SCAN,BUS_RESULTS,BUS_AUTH,BUS_ASSOC,BUS_CONNECT,
	BUS_DISCONNECT,BUS_NEW_KEY,BUS_DEL_KEY,BUS_STATION,BUS_CONTROL,BUS_FRAME,
	BUS_STATUS,BUS_COUNTRY,BUS_INDOOR,BUS_CANCEL_SCAN,
};

static int cfg80211_bus_mlme(struct wireless_dev*d,ipcbus_view req,enum cfg80211_bus_op op){
	struct cfg80211_bss*bss=cfg80211_arg_bss(d->wiphy,req);
	struct cfg80211_auth_request auth={.bss=bss};
	struct cfg80211_assoc_request assoc={.bss=bss};
	ipcbus_view v;
	int64_t type=0;
	int r;
	if(!bss)return ENOENT;
	if(op==BUS_AUTH){
		v=ipcbus_view_get(req,"auth_type");
		if(v.at&&!cfg80211_arg_int(req,"auth_type",0,UINT16_MAX,&type))return EINVAL;
		auth.auth_type=type;
		v=ipcbus_view_get(req,"auth_data");
		auth.auth_data=ipcbus_view_blob(v,&auth.auth_data_len);
		if(v.at&&!auth.auth_data)return EINVAL;
		return cfg80211_authenticate(d,&auth);
	}
	v=ipcbus_view_get(req,"ies");
	assoc.ie=ipcbus_view_blob(v,&assoc.ie_len);
	if(v.at&&!assoc.ie)return EINVAL;
	v=ipcbus_view_get(req,"privacy");
	if(v.at&&!ipcbus_view_bool(v,&assoc.privacy))return EINVAL;
	v=ipcbus_view_get(req,"mfp");
	if(v.at&&!ipcbus_view_bool(v,&assoc.mfp))return EINVAL;
	if(op==BUS_ASSOC)return cfg80211_associate(d,&assoc);
	/* Connect is the open-network convenience SME. */
	if(assoc.privacy||assoc.mfp||(bss->capability&0x10))return EOPNOTSUPP;
	if(assoc.ie_len>sizeof(d->assoc_ie)||!cfg80211_valid_ies(assoc.ie,assoc.ie_len))return EINVAL;
	r=cfg80211_authenticate(d,&auth);
	if(!r){
		d->connecting=true;
		d->assoc_ie_len=assoc.ie_len;
		if(assoc.ie_len)memcpy(d->assoc_ie,assoc.ie,assoc.ie_len);
	}
	return r;
}

static int cfg80211_bus_key(struct wireless_dev*d,ipcbus_view req,bool add){
	int64_t index,cipher;
	bool pairwise;
	struct key_params params={0};
	if(d->state!=CFG80211_ASSOCIATED)return ENOTCONN;
	if(!cfg80211_arg_int(req,"index",0,5,&index)||
		!ipcbus_view_bool(ipcbus_view_get(req,"pairwise"),&pairwise))return EINVAL;
	if(!add)return d->wiphy->ops->del_key?d->wiphy->ops->del_key(d->wiphy,d,index,pairwise):EOPNOTSUPP;
	if(!cfg80211_arg_int(req,"cipher",1,UINT32_MAX,&cipher))return EINVAL;
	params.cipher=cipher;
	params.key=ipcbus_view_blob(ipcbus_view_get(req,"key"),&params.key_len);
	ipcbus_view seq=ipcbus_view_get(req,"sequence");
	params.seq=ipcbus_view_blob(seq,&params.seq_len);
	if(seq.at&&!params.seq)return EINVAL;
	if(!params.key||params.key_len>32||params.seq_len>8)return EINVAL;
	return d->wiphy->ops->add_key?d->wiphy->ops->add_key(d->wiphy,d,index,pairwise,&params):EOPNOTSUPP;
}

static int cfg80211_bus_call(ipcbus_kcall*call,void*priv,enum cfg80211_bus_op op){
	struct wireless_dev*d=priv;
	struct wiphy*p=d->wiphy;
	ipcbus_view req=ipcbus_kcall_request(call);
	ipcbus_kwatch*cancel=NULL;
	uint64_t bus=ipcbus_kcall_bus(call);
	int r=0;
	if(op!=BUS_RESULTS&&op!=BUS_STATUS&&!ipcbus_kcall_capable(call,NS_CAP_NET_ADMIN))return EACCES;
	if(!ipcbus_view_is_null(req)&&ipcbus_view_type(req)!=IPCBUS_TYPE_MAP)return EINVAL;
	mutex_lock_uninterruptible(&p->lock);
	if(p->closing&&op!=BUS_CANCEL_SCAN){r=ENODEV;goto out;}
	if(op==BUS_SCAN||op==BUS_CANCEL_SCAN){
		ipcbus_view instance=ipcbus_view_get(req,"instance");
		int64_t value;
		if(instance.at&&(!ipcbus_view_int(instance,&value)||value!=(int64_t)p->index+1)){
			r=ENODEV;goto out;
		}
	}
	if(op==BUS_CLAIM){
		if(!bus){r=EINVAL;goto out;}
		if(d->owner){r=d->owner==bus?0:EBUSY;goto out;}
		r=ipcbus_kcall_watch_bus(call,cfg80211_owner_gone,d,&d->watch);
		if(!r){d->owner=bus;cfg80211_update_state(d);}
		goto out;
	}
	if(op==BUS_RESULTS){r=cfg80211_scan_results(p,call);goto out;}
	if(op==BUS_STATUS){
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);cfg80211_state_value(d,&w);
		r=cfg80211_reply(call,&w);ipcbus_writer_fini(&w);goto out;
	}
	if(op==BUS_INDOOR){
		bool indoor;
		if(d->owner&&d->owner!=bus)r=EACCES;
		else r=ipcbus_view_bool(ipcbus_view_get(req,"indoor"),&indoor)?cfg80211_set_indoor(p,indoor):EINVAL;
		goto out;
	}
	if(op==BUS_COUNTRY){
		size_t len;
		const char*alpha2=ipcbus_view_string(ipcbus_view_get(req,"alpha2"),&len);
		if(d->owner&&d->owner!=bus)r=EACCES;
		else r=alpha2&&len==2?cfg80211_set_country(p,(const uint8_t*)alpha2):EINVAL;
		goto out;
	}
	if((d->owner&&d->owner!=bus)||(!d->owner&&op!=BUS_SCAN&&op!=BUS_CONNECT&&op!=BUS_DISCONNECT)){r=EACCES;goto out;}
	if(op==BUS_CANCEL_SCAN){
		int64_t cookie;

		if(!cfg80211_arg_int(req,"cookie",1,INT64_MAX,&cookie))r=EINVAL;
		else if(p->scanning&&p->scan_req.cookie==(uint64_t)cookie){
			if(p->closing)r=EINPROGRESS;
			else if(!p->ops->abort_scan)r=EOPNOTSUPP;
			else{
				p->ops->abort_scan(p);
				if(p->scanning)r=EINPROGRESS;
			}
		}
		goto out;
	}
	if(op==BUS_CONNECT&&!d->owner&&!ipcbus_view_get(req,"ssid").at){r=EACCES;goto out;}
	if(op==BUS_RELEASE){
		cancel=d->watch;
		d->watch=NULL;
		d->owner=0;
		cfg80211_rsn_stop(d);
		if(p->scanning&&p->ops->abort_scan)p->ops->abort_scan(p);
		if(p->ops->disconnect)r=p->ops->disconnect(p,d,3);
		cfg80211_update_state(d);
		goto out;
	}
	net_device_info info;
	if((r=netdev_get_info(d->netdev,&info)))goto out;
	if(!(info.flags&NETDEV_F_UP)){r=ENETDOWN;goto out;}
	if(op==BUS_SCAN){
		r=cfg80211_bus_scan(p,req);
		if(!r){
			ipcbus_writer w;
			ipcbus_writer_init(&w,NULL,0);
			ipcbus_write_int(&w,p->scan_cookie);
			r=cfg80211_reply(call,&w);
			ipcbus_writer_fini(&w);
		}
	}else if(op==BUS_CONNECT&&ipcbus_view_get(req,"ssid").at)r=cfg80211_rsn_connect(d,req);
	else if(cfg80211_rsn_managed(d)&&op!=BUS_CONNECT&&op!=BUS_DISCONNECT){r=EBUSY;goto out;}
	else if(op==BUS_AUTH||op==BUS_ASSOC||op==BUS_CONNECT)r=cfg80211_bus_mlme(d,req,op);
	else if(op==BUS_NEW_KEY||op==BUS_DEL_KEY)r=cfg80211_bus_key(d,req,op==BUS_NEW_KEY);
	else if(op==BUS_DISCONNECT){
		int64_t reason=3;
		ipcbus_view v=ipcbus_view_get(req,"reason");
		if(v.at&&!cfg80211_arg_int(req,"reason",1,UINT16_MAX,&reason))r=EINVAL;
		else{
			cfg80211_rsn_stop(d);
			if(p->scanning&&p->ops->abort_scan)p->ops->abort_scan(p);
			r=p->ops->disconnect?p->ops->disconnect(p,d,reason):EOPNOTSUPP;
		}
	}else if(op==BUS_STATION){
		bool authorized;
		if(!ipcbus_view_bool(ipcbus_view_get(req,"authorized"),&authorized))r=EINVAL;
		else if(d->state!=CFG80211_ASSOCIATED)r=ENOTCONN;
		else if(!p->ops->set_station)r=EOPNOTSUPP;
		else if(!(r=p->ops->set_station(p,d,authorized))){d->authorized=authorized;cfg80211_update_state(d);}
	}else{
		size_t len=0;
		const uint8_t*data=ipcbus_view_blob(ipcbus_view_get(req,"frame"),&len);
		if(!data||len>2304)r=EINVAL;
		else if(op==BUS_CONTROL){
			bool unencrypted=false;
			ipcbus_view value=ipcbus_view_get(req,"unencrypted");
			if(value.at&&!ipcbus_view_bool(value,&unencrypted))r=EINVAL;
			else r=p->ops->control_port_tx?p->ops->control_port_tx(p,d,data,len,unencrypted):EOPNOTSUPP;
		}else r=p->ops->mgmt_tx?p->ops->mgmt_tx(p,d,data,len):EOPNOTSUPP;
	}
out:
	mutex_unlock(&p->lock);
	ipcbus_kwatch_cancel(cancel);
	return r;
}

/* Everything below answers with positive errnos, a method with negative ones. */
#define BUS_HANDLER(_name,_op) \
	static int bus_##_name(ipcbus_kcall*call,void*priv){return -cfg80211_bus_call(call,priv,_op);}
BUS_HANDLER(claim,BUS_CLAIM)
BUS_HANDLER(release,BUS_RELEASE)
BUS_HANDLER(scan,BUS_SCAN)
BUS_HANDLER(cancel_scan, BUS_CANCEL_SCAN)
BUS_HANDLER(results,BUS_RESULTS)
BUS_HANDLER(status,BUS_STATUS)
BUS_HANDLER(auth,BUS_AUTH)
BUS_HANDLER(assoc,BUS_ASSOC)
BUS_HANDLER(connect,BUS_CONNECT)
BUS_HANDLER(disconnect,BUS_DISCONNECT)
BUS_HANDLER(new_key,BUS_NEW_KEY)
BUS_HANDLER(del_key,BUS_DEL_KEY)
BUS_HANDLER(station,BUS_STATION)
BUS_HANDLER(control,BUS_CONTROL)
BUS_HANDLER(frame,BUS_FRAME)
BUS_HANDLER(country,BUS_COUNTRY)
BUS_HANDLER(indoor,BUS_INDOOR)

static int cfg80211_property(const char*path,const char*name,ipcbus_writer*w,ipcbus_kproperty**prop){
	const void*data;
	size_t len;
	int r=ipcbus_writer_finish(w,&data,&len);
	if(!r)r=ipcbus_kproperty_create_mode(path,name,IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,data,len,NULL,NULL,prop);
	ipcbus_writer_reset(w);
	return r;
}

static int cfg80211_link_property(const char*path,const char*name,
	ipcbus_kproperty_read_fn read,void*priv,ipcbus_kproperty**prop){
	return ipcbus_kproperty_create_lazy(path,name,IPCBUS_PROP_READONLY,0444,
		NULL,read,priv,prop);
}

static int wireless_device_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct wiphy*p=priv;
	char path[WIRELESS_DEVICE_PATH_MAX];
	(void)read;
	if(!p->dev||!p->dev->id[0]||kobject_bus_path(path,sizeof(path),
	   "/kernel/device",p->dev->id))return ipcbus_write_null(w);
	return ipcbus_write_string(w,path);
}

static int wireless_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct wiphy*p=priv;
	(void)read;
	return ipcbus_write_int(w,(int64_t)p->index+1);
}

static int wireless_interface_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct wiphy*p=priv;
	char path[WIRELESS_LINK_PATH_MAX];
	(void)read;
	if(!p->wdev||!p->wdev->netdev||netdev_ipcbus_path(p->wdev->netdev,
	   path,sizeof(path)))return ipcbus_write_null(w);
	return ipcbus_write_string(w,path);
}

static int wireless_rfkill_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct wiphy*p=priv;
	char path[RFKILL_IPCBUS_PATH_MAX];
	(void)read;
	if(!p->radio||rfkill_ipcbus_path(p->radio,path,sizeof(path)))
		return ipcbus_write_null(w);
	return ipcbus_write_string(w,path);
}

static int rfkill_property(const char*path,struct wiphy*p,ipcbus_kproperty**out){
	return ipcbus_kproperty_create_lazy(path,"Rfkill",IPCBUS_PROP_READONLY,
		IPCBUS_SYSTEM_ONLY|0444,NULL,wireless_rfkill_read,p,out);
}

int cfg80211_bus_register(struct wiphy*p){
	static const struct{const char*name;ipcbus_kmethod_fn fn;uint32_t flags;}methods[]={
		{"Claim",bus_claim,0},{"Release",bus_release,0},{"Scan",bus_scan,0},
		{"CancelScan",bus_cancel_scan,0},
		{"ScanResults",bus_results,0},{"Status",bus_status,0},
		{"Authenticate",bus_auth,0},{"Associate",bus_assoc,0},
		{"Connect",bus_connect,IPCBUS_REG_SECRET},{"Disconnect",bus_disconnect,0},
		{"NewKey",bus_new_key,0},{"DelKey",bus_del_key,0},{"SetStation",bus_station,0},
		{"ControlPortTx",bus_control,0},{"TxFrame",bus_frame,0},
		{"SetCountry",bus_country,0},
		{"SetIndoor",bus_indoor,0},
	};
	struct wireless_dev*d=p->wdev;
	static_assert(ARRAY_SIZE(methods)<=ARRAY_SIZE(d->methods),"wireless method capacity");
	ipcbus_writer w;
	char path[64];
	int r;
	snprintf(path,sizeof(path),"/kernel/wireless/%s",p->name);
	snprintf(d->path,sizeof(d->path),"/kernel/wireless/%s",d->netdev->name);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"interface");ipcbus_write_string(&w,d->netdev->name);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"station");
	ipcbus_write_key(&w,"auth_types");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<32;i++)if(p->auth_types&(1U<<i))ipcbus_write_int(&w,i);
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"mfp");ipcbus_write_bool(&w,p->mfp);
	ipcbus_write_key(&w,"max_interfaces");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"ciphers");ipcbus_write_array_begin(&w);
	for(size_t i=0;i<p->n_ciphers;i++)ipcbus_write_int(&w,p->ciphers[i]);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if((r=cfg80211_property(path,"Info",&w,&p->info)))goto out;
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<p->n_channels;i++){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"frequency");ipcbus_write_int(&w,p->channels[i].center_freq);
		ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,p->channels[i].flags);
		ipcbus_write_key(&w,"max_power_dbm");ipcbus_write_int(&w,p->channels[i].max_power);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	if((r=cfg80211_property(path,"Regulatory",&w,&p->regulatory)))goto out;
	if((r=cfg80211_link_property(path,"Device",wireless_device_read,p,
	   &p->device_prop)))goto out;
	if((r=cfg80211_link_property(path,"Instance",wireless_instance_read,p,
	   &p->instance_prop)))goto out;
	if((r=cfg80211_link_property(path,"NetworkInterface",
	   wireless_interface_read,p,&p->interface_prop)))goto out;
	if((r=rfkill_property(path,p,&p->rfkill_prop)))goto out;
	cfg80211_state_value(d,&w);
	if((r=cfg80211_property(d->path,"State",&w,&d->state_prop)))goto out;
	if((r=cfg80211_link_property(d->path,"Device",wireless_device_read,p,
	   &d->device_prop)))goto out;
	if((r=cfg80211_link_property(d->path,"Instance",wireless_instance_read,p,
	   &d->instance_prop)))goto out;
	if((r=cfg80211_link_property(d->path,"NetworkInterface",
	   wireless_interface_read,p,&d->interface_prop)))goto out;
	if((r=rfkill_property(d->path,p,&d->rfkill_prop)))goto out;
	if((r=ipcbus_kchannel_create_mode(d->path,"Events",IPCBUS_SYSTEM_ONLY|0444,&d->events)))goto out;
	for(size_t i=0;i<sizeof(methods)/sizeof(methods[0]);i++){
		r=ipcbus_kmethod_create_group(d->path,methods[i].name,methods[i].flags,IPCBUS_GROUP_NETADMIN,
			IPCBUS_SYSTEM_ONLY|((methods[i].fn==bus_results||methods[i].fn==bus_status)?0555:0750),methods[i].fn,d,&d->methods[d->n_methods]);
		if(r)goto out;
		d->n_methods++;
	}
out:
	ipcbus_writer_fini(&w);
	if(r)cfg80211_bus_unregister(p);
	return r;
}

void cfg80211_bus_unregister(struct wiphy*p){
	struct wireless_dev*d=p->wdev;
	ipcbus_kwatch*watch;
	while(d->n_methods)ipcbus_kmethod_destroy(d->methods[--d->n_methods]);
	mutex_lock_uninterruptible(&p->lock);
	watch=d->watch;
	d->watch=NULL;
	d->owner=0;
	crypto_sae_free(d->sae);
	d->sae=NULL;
	mutex_unlock(&p->lock);
	ipcbus_kwatch_cancel(watch);
	if(d->events)ipcbus_kchannel_destroy(d->events);
	if(d->state_prop)ipcbus_kproperty_destroy(d->state_prop);
	if(d->device_prop)ipcbus_kproperty_destroy(d->device_prop);
	if(d->instance_prop)ipcbus_kproperty_destroy(d->instance_prop);
	if(d->interface_prop)ipcbus_kproperty_destroy(d->interface_prop);
	if(d->rfkill_prop)ipcbus_kproperty_destroy(d->rfkill_prop);
	if(p->info)ipcbus_kproperty_destroy(p->info);
	if(p->regulatory)ipcbus_kproperty_destroy(p->regulatory);
	if(p->device_prop)ipcbus_kproperty_destroy(p->device_prop);
	if(p->instance_prop)ipcbus_kproperty_destroy(p->instance_prop);
	if(p->interface_prop)ipcbus_kproperty_destroy(p->interface_prop);
	if(p->rfkill_prop)ipcbus_kproperty_destroy(p->rfkill_prop);
	d->events=NULL;
	d->state_prop=NULL;
	d->device_prop=NULL;
	d->instance_prop=NULL;
	d->interface_prop=NULL;
	d->rfkill_prop=NULL;
	p->info=NULL;
	p->regulatory=NULL;
	p->device_prop=NULL;
	p->instance_prop=NULL;
	p->interface_prop=NULL;
	p->rfkill_prop=NULL;
}
