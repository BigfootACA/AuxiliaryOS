/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Ports: an interface given to a master, a bridge or a bond, which takes
 * every frame that comes in on it and sends out on it. Any Ethernet interface can be
 * one, made here or not, but not a master itself, and of one master at a
 * time. It is put in promiscuous mode while it is one, so that a card that
 * filters by address passes on what is for others.
 */
#define TAG "link"
#include<kernel/core/initdata.h>
#include"link-private.h"

typedef struct link_port{
	struct link_port*next;
	net_device*dev;
	net_device*master;
}link_port;

static spinlock port_lock=spinlock_initiator;
static link_port*ports;

bool link_is_master(net_device*dev){
	return dev->ops==&link_bridge_ops||dev->ops==&link_bond_ops;
}

net_device*link_port_master(net_device*dev){
	net_device*master=NULL;
	spinlock_lock(&port_lock);
	for(link_port*p=ports;p&&!master;p=p->next)if(p->dev==dev)master=netdev_get(p->master);
	spinlock_unlock(&port_lock);
	return master;
}

bool ethernet_port_receive(
	net_device*dev,const void*frame,size_t length,
	const net_packet_info*info,int*r
){
	net_device*master;
	if(!__atomic_load_n(&ports,__ATOMIC_RELAXED)||!(master=link_port_master(dev)))return false;
	*r=link_of(master)->kind==LINK_BOND?link_bond_receive(master,dev,frame,length,info):
		link_bridge_receive(master,dev,frame,length,info);
	netdev_put(master);
	return true;
}

size_t link_ports(net_device*master,net_device**out,size_t max){
	size_t n=0;
	spinlock_lock(&port_lock);
	for(link_port*p=ports;p&&n<max;p=p->next)if(p->master==master)out[n++]=netdev_get(p->dev);
	spinlock_unlock(&port_lock);
	return n;
}

int link_port_add(net_device*master,net_device*dev){
	net_device_info info;
	link_port*p;
	size_t n=0;
	int r=0;
	if(dev==master||link_is_master(dev))return ELOOP;
	// nor a vlan tagged on the master, down through vlans on vlans: what it sends it would hand back to it
	for(net_device*x=netdev_get(dev);x;){
		net_device*lower=x->ops==&link_vlan_ops?link_vlan_lower(x):NULL;
		netdev_put(x);
		if(lower&&lower==master){
			netdev_put(lower);
			return ELOOP;
		}
		x=lower;
	}
	if(netdev_get_info(dev,&info)||info.type!=ARPHRD_ETHER||info.addr_len!=ETH_ALEN)return EPROTONOSUPPORT;
	if(!(p=zalloc(sizeof(*p))))return ENOMEM;
	spinlock_lock(&port_lock);
	for(link_port*at=ports;at;at=at->next){
		if(at->dev==dev)r=EBUSY;
		if(at->master==master)n++;
	}
	if(!r&&n>=LINK_PORTS_MAX)r=ENOSPC;
	if(!r){
		link_port**at=&ports;
		p->dev=netdev_get(dev);
		p->master=netdev_get(master);
		// last, so each master's are in the order given, which a bond goes by
		while(*at)at=&(*at)->next;
		__atomic_store_n(at,p,__ATOMIC_RELEASE);
	}
	spinlock_unlock(&port_lock);
	if(r){
		free(p);
		return r;
	}
	(void)netdev_change_rx_mode(dev,NETDEV_F_PROMISC,1);
	return 0;
}

/*
 * Each in gone let go of, its master forgetting it; rx: its promiscuous
 * mode given back, which an interface going away has already lost.
 */
static void ports_free(link_port*gone,bool rx){
	link_port*p;
	while((p=gone)){
		gone=p->next;
		if(link_of(p->master)->kind==LINK_BOND)link_bond_port_gone(p->master,p->dev);
		else link_bridge_port_gone(p->master,p->dev);
		if(rx)(void)netdev_change_rx_mode(p->dev,NETDEV_F_PROMISC,-1);
		netdev_put(p->dev);
		netdev_put(p->master);
		free(p);
	}
}

// dev's own entry, or master's every one, taken off the list
static link_port*ports_take(net_device*dev,net_device*master){
	link_port*gone=NULL,*p;
	spinlock_lock(&port_lock);
	for(link_port**at=&ports;(p=*at);){
		if((dev&&p->dev==dev)||(master&&p->master==master)){
			*at=p->next;
			p->next=gone;
			gone=p;
		}else at=&p->next;
	}
	spinlock_unlock(&port_lock);
	return gone;
}

int link_port_remove(net_device*dev){
	link_port*gone=ports_take(dev,NULL);
	if(!gone)return ENOENT;
	ports_free(gone,true);
	return 0;
}

void link_ports_release(net_device*master){
	ports_free(ports_take(NULL,master),true);
}

/*
 * An interface going away: off the master it was a port of, and, as a
 * master, its ports let go; their promiscuous mode is theirs to give back.
 */
static void port_gone(net_device*dev){
	ports_free(ports_take(dev,NULL),false);
	ports_free(ports_take(NULL,dev),true);
}

static netdev_unregister_notifier port_notifier={.notify=port_gone};

static void port_notifier_init(void){
	int r;
	if((r=netdev_register_unregister_notifier(&port_notifier)))
		log_error("ports: cannot watch interfaces going away: %s",strerror(r));
}
REGISTER_TASK_INIT(port_notifier_init);
