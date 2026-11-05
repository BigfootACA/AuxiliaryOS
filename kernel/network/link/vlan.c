/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * vlan: 802.1Q on an Ethernet interface. What it sends goes out on the
 * interface below with its id in a tag; what comes in there with that tag
 * comes in on it, untagged. It has the address of the interface below,
 * which takes what is sent to it, and an MTU short of that one's by the
 * tag.
 */
#define TAG "link"
#include<kernel/core/initdata.h>
#include"link-private.h"

#define VLAN_HLEN 4

typedef struct vlan_entry{
	struct vlan_entry*next;
	net_device*dev;
	net_device*lower;
	uint16_t vid;
	// the address below as last followed: the vlan's own still that one follows on, one set since is kept
	uint8_t last_lower[ETH_ALEN];
}vlan_entry;

static spinlock vlan_lock=spinlock_initiator;
static vlan_entry*vlans;

net_device*ethernet_vlan_device(net_device*lower,uint16_t vid){
	net_device*dev=NULL;
	if(!vlans)return NULL;
	spinlock_lock(&vlan_lock);
	for(vlan_entry*e=vlans;e&&!dev;e=e->next)if(e->lower==lower&&e->vid==vid)dev=netdev_get(e->dev);
	spinlock_unlock(&vlan_lock);
	return dev;
}

bool netdev_vlan_configured(net_device*lower,uint16_t vid){
	bool found=false;
	if(!vlans)return false;
	spinlock_lock(&vlan_lock);
	for(vlan_entry*e=vlans;e&&!found;e=e->next)found=e->lower==lower&&e->vid==vid;
	spinlock_unlock(&vlan_lock);
	return found;
}

static net_device*lower_of(net_device*dev);

int link_vlan_attach(net_device*dev,net_device*lower,uint16_t vid){
	net_device_info info;
	vlan_entry*e;
	int r=0;
	if(!vid||vid>4094)return EINVAL;
	if(netdev_get_info(lower,&info)||info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN)return EPROTONOSUPPORT;
	/*
	 * A vlan on a vlan, as 802.1ad's two tags have it, and no deeper: a
	 * frame of as many tags as vlans are stacked would be taken in a call
	 * deeper for each, from anyone who sends one.
	 */
	if(lower->ops==&link_vlan_ops){
		net_device*below=lower_of(lower);
		bool deep=below&&below->ops==&link_vlan_ops;
		if(below)netdev_put(below);
		if(deep)return ELOOP;
	}
	if(info.mtu<=ETH_MIN_MTU+VLAN_HLEN)return EINVAL;
	if(!(e=zalloc(sizeof(*e))))return ENOMEM;
	// the address below, which takes what comes in for it
	if((r=netdev_set_address(dev,info.dev_addr,ETH_ALEN))){
		free(e);
		return r;
	}
	dev->mtu=info.mtu-VLAN_HLEN;
	e->dev=dev;
	e->lower=netdev_get(lower);
	e->vid=vid;
	memcpy(e->last_lower,info.dev_addr,ETH_ALEN);
	link_of(dev)->lower=e->lower;
	link_of(dev)->vid=vid;
	spinlock_lock(&vlan_lock);
	for(vlan_entry*at=vlans;at;at=at->next)if(at->lower==lower&&at->vid==vid)r=EEXIST;
	if(!r){
		e->next=vlans;
		vlans=e;
	}
	spinlock_unlock(&vlan_lock);
	if(r){
		netdev_put(e->lower);
		link_of(dev)->lower=NULL;
		free(e);
		return r;
	}
	// a card that filters by id lets this one through
	(void)netdev_vlan_rx_add_vid(lower,ETH_P_8021Q,vid);
	return 0;
}

void link_vlan_detach(net_device*dev){
	vlan_entry*e=NULL;
	spinlock_lock(&vlan_lock);
	for(vlan_entry**at=&vlans;*at;at=&(*at)->next)if((*at)->dev==dev){
		e=*at;
		*at=e->next;
		link_of(dev)->lower=NULL;
		break;
	}
	spinlock_unlock(&vlan_lock);
	if(!e)return;
	(void)netdev_vlan_rx_kill_vid(e->lower,ETH_P_8021Q,e->vid);
	netdev_put(e->lower);
	free(e);
}

// what dev is tagged on, held, NULL once it is taken off it
static net_device*lower_of(net_device*dev){
	net_device*lower;
	spinlock_lock(&vlan_lock);
	lower=link_of(dev)->lower?netdev_get(link_of(dev)->lower):NULL;
	spinlock_unlock(&vlan_lock);
	return lower;
}

net_device*link_vlan_lower(net_device*dev){
	return lower_of(dev);
}

uint8_t link_vlan_priority(net_device*dev){
	return link_of(dev)->priority;
}

void link_vlan_set_priority(net_device*dev,uint8_t priority){
	if(priority<=7)link_of(dev)->priority=priority;
}

/*
 * The interface below going away, by whoever had it: the vlans on it are
 * taken off it and lose their carrier, there still until they are taken
 * apart themselves.
 */
static void lower_gone(net_device*lower){
	vlan_entry*gone=NULL,*e;
	spinlock_lock(&vlan_lock);
	for(vlan_entry**at=&vlans;(e=*at);){
		if(e->lower!=lower){
			at=&e->next;
			continue;
		}
		*at=e->next;
		link_of(e->dev)->lower=NULL;
		e->next=gone;
		gone=e;
	}
	spinlock_unlock(&vlan_lock);
	while((e=gone)){
		gone=e->next;
		(void)netdev_set_carrier(e->dev,false);
		netdev_put(e->lower);
		free(e);
	}
}

/*
 * The interface below took another address or MTU. A vlan whose address
 * was still the one below follows it, as the card below now takes only
 * that, which it otherwise would no longer hear what is sent to it at;
 * one given an address of its own keeps it. One whose MTU no longer fits
 * below with the tag comes down to what does. Every vlan on it, however
 * many: counted first, room made for them with no lock held, and counted
 * again should more have come meanwhile.
 */
static void lower_changed(net_device*lower){
	struct follower{net_device*dev;uint8_t was[ETH_ALEN];}*them=NULL;
	net_device_info below,info;
	size_t n=0,cap=0;
	if(netdev_get_info(lower,&below)||below.addr_len!=ETH_ALEN)return;
	for(;;){
		size_t count=0;
		spinlock_lock(&vlan_lock);
		for(vlan_entry*e=vlans;e;e=e->next)if(e->lower==lower)count++;
		if(count<=cap){
			for(vlan_entry*e=vlans;e;e=e->next){
				if(e->lower!=lower||!(them[n].dev=netdev_get(e->dev)))continue;
				memcpy(them[n].was,e->last_lower,ETH_ALEN);
				memcpy(e->last_lower,below.dev_addr,ETH_ALEN);
				n++;
			}
			spinlock_unlock(&vlan_lock);
			break;
		}
		spinlock_unlock(&vlan_lock);
		free(them);
		if(!(them=malloc((cap=count)*sizeof(*them)))){
			log_warn("%s: no memory to have its vlans follow it",below.name);
			return;
		}
	}
	for(size_t i=0;i<n;i++){
		net_device*dev=them[i].dev;
		if(!netdev_get_info(dev,&info)){
			if(info.addr_len==ETH_ALEN&&!memcmp(info.dev_addr,them[i].was,ETH_ALEN)&&
				memcmp(info.dev_addr,below.dev_addr,ETH_ALEN))
				(void)netdev_set_address(dev,below.dev_addr,ETH_ALEN);
			if(below.mtu>VLAN_HLEN&&info.mtu+VLAN_HLEN>below.mtu)
				(void)netdev_set_mtu(dev,below.mtu-VLAN_HLEN);
		}
		netdev_put(dev);
	}
	free(them);
}

static netdev_unregister_notifier vlan_notifier={.notify=lower_gone,.changed=lower_changed};

static void vlan_notifier_init(void){
	int r;
	if((r=netdev_register_unregister_notifier(&vlan_notifier)))
		log_error("vlan: cannot watch interfaces going away: %s",strerror(r));
}
REGISTER_TASK_INIT(vlan_notifier_init);

static int vlan_open(net_device*dev){
	net_device*lower=lower_of(dev);
	if(!lower)return ENODEV;
	netdev_put(lower);
	return netdev_set_carrier(dev,true);
}

static int vlan_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

// the frame with its tag, after the two addresses, out on the interface below
static int vlan_xmit(net_device*dev,const void*frame,size_t length){
	uint16_t vid=link_of(dev)->vid;
	uint8_t priority=link_of(dev)->priority;
	net_device*lower;
	uint8_t*tagged;
	int r;
	if(length<ETH_HLEN)return EINVAL;
	if(!(lower=lower_of(dev)))return ENETDOWN;
	if(!(tagged=malloc(length+VLAN_HLEN))){
		netdev_put(lower);
		return ENOMEM;
	}
	memcpy(tagged,frame,2*ETH_ALEN);
	tagged[12]=ETH_P_8021Q>>8;
	tagged[13]=ETH_P_8021Q&0xff;
	tagged[14]=(uint8_t)(((priority&7)<<5)|((vid>>8)&0x0f));
	tagged[15]=(uint8_t)(vid&0xff);
	memcpy(tagged+2*ETH_ALEN+VLAN_HLEN,(const uint8_t*)frame+2*ETH_ALEN,length-2*ETH_ALEN);
	// handed on within this send, as a veth's or a bridge's is: as deep as links may go
	if(link_nest_enter()){
		r=netdev_queue_xmit(lower,tagged,length+VLAN_HLEN);
		link_nest_leave();
	}else r=ELOOP;
	free(tagged);
	netdev_put(lower);
	return r;
}

static int vlan_set_mtu(net_device*dev,uint32_t mtu){
	net_device_info info;
	net_device*lower=lower_of(dev);
	int r;
	if(!lower)return ENODEV;
	r=netdev_get_info(lower,&info);
	netdev_put(lower);
	if(r)return EINVAL;
	return mtu>=ETH_MIN_MTU&&mtu+VLAN_HLEN<=info.mtu?0:EINVAL;
}

const net_device_ops link_vlan_ops={
	.open=vlan_open,
	.stop=vlan_stop,
	.start_xmit=vlan_xmit,
	.set_mtu=vlan_set_mtu,
};
