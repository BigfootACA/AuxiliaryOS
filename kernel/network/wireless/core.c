/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/net/ethernet.h>
#include"core.h"
#include<stdio.h>

static mutex cfg80211_mutex=mutex_initiator("cfg80211-registry");
static struct wiphy*wiphys;
static unsigned next_index;
static ipcbus_kmethod*phys;
static ipcbus_kchannel*phy_events;
static uint64_t phy_sequence;

static void cfg80211_phy_event(struct wiphy*p,const char*type){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,type);
	ipcbus_write_key(&w,"sequence");ipcbus_write_int(&w,++phy_sequence);
	ipcbus_write_key(&w,"phy");ipcbus_write_string(&w,p->name);
	ipcbus_write_key(&w,"interface");ipcbus_write_string(&w,p->wdev->netdev->name);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&len))ipcbus_kchannel_send(phy_events,data,len);
	ipcbus_writer_fini(&w);
}

static int cfg80211_phys(ipcbus_kcall*call,void*priv){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	(void)priv;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	mutex_lock_uninterruptible(&cfg80211_mutex);
	for(struct wiphy*p=wiphys;p;p=p->next)ipcbus_write_string(&w,p->name);
	mutex_unlock(&cfg80211_mutex);
	ipcbus_write_array_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

struct wiphy*wiphy_new(const struct cfg80211_ops*ops,size_t priv_size){
	struct wiphy*p;
	if(!ops||priv_size>SIZE_MAX-sizeof(*p))return NULL;
	if(!(p=zalloc(sizeof(*p)+priv_size)))return NULL;
	p->scan_tracker=zalloc(sizeof(*p->scan_tracker));
	if(!p->scan_tracker){free(p);return NULL;}
	p->scan_tracker->refs=1;
	mutex_init(&p->lock,"wiphy");
	p->ops=ops;
	p->auth_types=1;
	memcpy(p->country,"00",2);
	memcpy(p->requested_country,"00",2);
	p->priv=p+1;
	return p;
}

int wiphy_register(struct wiphy*p){
	int r;
	if(!p||!p->wdev||!p->wdev->netdev||!p->channels||!p->n_channels||
		p->n_channels>CFG80211_MAX_CHANNELS||p->n_ciphers>4||
		!ethernet_address_valid(p->perm_addr))return EINVAL;
	for(size_t i=0;i<p->n_channels;i++){
		if(!p->channels[i].center_freq)return EINVAL;
		for(size_t j=0;j<i;j++)
			if(p->channels[i].center_freq==p->channels[j].center_freq)return EINVAL;
	}
	mutex_lock_uninterruptible(&cfg80211_mutex);
	if(p->registered){r=EALREADY;goto out;}
	if(!phys){
		r=ipcbus_kmethod_create_group("/kernel/wireless","Phys",0,0,IPCBUS_SYSTEM_ONLY|0555,cfg80211_phys,NULL,&phys);
		if(r)goto out;
	}
	if(!phy_events&&(r=ipcbus_kchannel_create("/kernel/wireless","Events",&phy_events)))goto out;
	if(next_index==UINT32_MAX){r=ENOSPC;goto out;}
	p->index=next_index++;
	p->scan_tracker->instance=(uint64_t)p->index+1;
	snprintf(p->name,sizeof(p->name),"phy%u",p->index);
	p->wdev->wiphy=p;
	if(!p->dev)p->dev=p->wdev->netdev->parent;
	cfg80211_rsn_init(p->wdev);
	p->closing=false;
	if((r=cfg80211_bus_register(p)))goto out;
	p->registered=true;
	p->next=wiphys;
	wiphys=p;
	cfg80211_phy_event(p,"NewWiphy");
out:
	mutex_unlock(&cfg80211_mutex);
	return r;
}

void wiphy_unregister(struct wiphy*p){
	struct wiphy**at;
	if(!p)return;
	mutex_lock_uninterruptible(&cfg80211_mutex);
	mutex_lock_uninterruptible(&p->lock);
	bool registered=p->registered;
	p->closing=true;
	p->registered=false;
	for(at=&wiphys;*at&&*at!=p;at=&(*at)->next);
	if(*at)*at=p->next;
	mutex_unlock(&p->lock);
	if(registered)cfg80211_phy_event(p,"DelWiphy");
	mutex_unlock(&cfg80211_mutex);
	cfg80211_bus_unregister(p);
	cfg80211_rsn_free(p->wdev);
}

void wiphy_free(struct wiphy*p){
	if(p&&!p->registered){cfg80211_scan_tracker_put(p->scan_tracker);free(p);}
}

int cfg80211_scan_tracker_get(const char*path,ipcbus_kconn*owner,struct cfg80211_scan_tracker**out){
	int r=ENODEV;
	uint64_t id=ipcbus_kconn_id(owner);
	if(!path||!id||!out)return EINVAL;
	*out=NULL;
	mutex_lock_uninterruptible(&cfg80211_mutex);
	for(struct wiphy*p=wiphys;p;p=p->next){
		mutex_lock_uninterruptible(&p->lock);
		if(!p->closing&&p->registered&&p->wdev&&p->wdev->owner==id&&!strcmp(p->wdev->path,path)){
			__atomic_add_fetch(&p->scan_tracker->refs,1,__ATOMIC_RELAXED);
			*out=p->scan_tracker,r=0;
		}
		mutex_unlock(&p->lock);
		if(!r)break;
	}
	mutex_unlock(&cfg80211_mutex);
	return r;
}

void cfg80211_scan_tracker_put(struct cfg80211_scan_tracker*tracker){
	if(tracker&&__atomic_sub_fetch(&tracker->refs,1,__ATOMIC_ACQ_REL)==0)free(tracker);
}

uint64_t cfg80211_scan_tracker_instance(struct cfg80211_scan_tracker*tracker){return tracker?tracker->instance:0;}
uint64_t cfg80211_scan_tracker_started(struct cfg80211_scan_tracker*tracker){
	return tracker?__atomic_load_n(&tracker->started,__ATOMIC_ACQUIRE):0;
}
bool cfg80211_scan_tracker_completed(struct cfg80211_scan_tracker*tracker,uint64_t cookie){
	return tracker&&cookie&&__atomic_load_n(&tracker->completed,__ATOMIC_ACQUIRE)>=cookie;
}

const struct ieee80211_channel*ieee80211_get_channel(struct wiphy*p,uint32_t freq){
	for(size_t i=0;i<p->n_channels;i++)
		if(p->channels[i].center_freq==freq)return &p->channels[i];
	return NULL;
}

bool cfg80211_netdev_is_wireless(net_device*netdev){
	bool wireless=false;
	if(!netdev)return false;
	mutex_lock_uninterruptible(&cfg80211_mutex);
	for(struct wiphy*p=wiphys;p;p=p->next)if(p->wdev&&p->wdev->netdev==netdev){
		wireless=true;
		break;
	}
	mutex_unlock(&cfg80211_mutex);
	return wireless;
}
