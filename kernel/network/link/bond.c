/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * bond: its ports one link. In active-backup, the first port given it that
 * is up with carrier sends and receives, and while it stays so it is the
 * one; what comes in on the others is dropped. In round-robin, each frame
 * goes out on the next port that is up with carrier, and what comes in on
 * any is the bond's. It sends with an address of its own, which its ports,
 * promiscuous, take in for it.
 */
#define TAG "link"
#include"link-private.h"

typedef struct bond{
	link_bond_mode mode;
	// active-backup: the ifindex of the port it sends on, 0 when none is chosen yet
	uint32_t active;
	// round-robin: frames sent, for the next port
	uint32_t sent;
}bond;

const size_t link_bond_size=sizeof(bond);

static const char*const mode_names[]={
	[LINK_BOND_ACTIVE_BACKUP]="active-backup",
	[LINK_BOND_ROUND_ROBIN]="round-robin",
};

static bond*bond_of(net_device*dev){
	return (bond*)link_of(dev)->own;
}

int link_bond_mode_parse(const char*name,link_bond_mode*mode){
	if(!name){
		*mode=LINK_BOND_ACTIVE_BACKUP;
		return 0;
	}
	for(size_t i=0;i<sizeof(mode_names)/sizeof(*mode_names);i++)if(!strcmp(name,mode_names[i])){
		*mode=(link_bond_mode)i;
		return 0;
	}
	return EINVAL;
}

void link_bond_init(net_device*dev,link_bond_mode mode){
	bond_of(dev)->mode=mode;
}

const char*link_bond_mode_name(net_device*dev){
	return mode_names[bond_of(dev)->mode];
}

static bool usable(net_device*dev){
	net_device_info info;
	return !netdev_get_info(dev,&info)&&(info.flags&(NETDEV_F_UP|NETDEV_F_RUNNING))==(NETDEV_F_UP|NETDEV_F_RUNNING);
}

// the port it sends on now, held, NULL when none can
static net_device*bond_port(net_device*dev){
	net_device*ports[LINK_PORTS_MAX],*pick=NULL;
	size_t n=link_ports(dev,ports,LINK_PORTS_MAX),ok=0;
	bond*b=bond_of(dev);
	if(b->mode==LINK_BOND_ACTIVE_BACKUP){
		uint32_t active=__atomic_load_n(&b->active,__ATOMIC_RELAXED);
		for(size_t i=0;i<n&&!pick;i++)if(ports[i]->ifindex==active&&usable(ports[i]))pick=ports[i];
		// the one there was gone or down: the first given it that can
		for(size_t i=0;i<n&&!pick;i++)if(usable(ports[i]))pick=ports[i];
		if(pick&&pick->ifindex!=active){
			__atomic_store_n(&b->active,pick->ifindex,__ATOMIC_RELAXED);
			if(active)log_info("%s: sends on %s now",dev->name,pick->name);
		}
	}else{
		bool can[LINK_PORTS_MAX];
		for(size_t i=0;i<n;i++)if((can[i]=usable(ports[i])))ok++;
		if(ok){
			size_t k=__atomic_fetch_add(&b->sent,1,__ATOMIC_RELAXED)%ok;
			for(size_t i=0;i<n&&!pick;i++)if(can[i]&&!k--)pick=ports[i];
		}
	}
	for(size_t i=0;i<n;i++)if(ports[i]!=pick)netdev_put(ports[i]);
	return pick;
}

const char*link_bond_active(net_device*dev,char name[NETDEV_NAME_LEN]){
	net_device*port;
	if(bond_of(dev)->mode!=LINK_BOND_ACTIVE_BACKUP||!(port=bond_port(dev)))return NULL;
	memcpy(name,port->name,NETDEV_NAME_LEN);
	netdev_put(port);
	return name;
}

int link_bond_receive(
	net_device*master,net_device*port,const void*frame,size_t length,
	const net_packet_info*info
){
	bond*b=bond_of(master);
	if(b->mode==LINK_BOND_ACTIVE_BACKUP&&port->ifindex!=__atomic_load_n(&b->active,__ATOMIC_RELAXED)){
		// the backup's, unless the one that was active has gone
		net_device*now=bond_port(master);
		bool backup=!now||now!=port;
		if(now)netdev_put(now);
		if(backup)return 0;
	}
	return ethernet_receive_info(master,frame,length,info);
}

void link_bond_port_gone(net_device*master,net_device*port){
	bond*b=bond_of(master);
	uint32_t active=port->ifindex;
	// chosen again when next it sends or receives
	(void)__atomic_compare_exchange_n(&b->active,&active,0,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED);
}

static int bond_open(net_device*dev){
	return netdev_set_carrier(dev,true);
}

static int bond_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

static int bond_xmit(net_device*dev,const void*frame,size_t length){
	net_device*port=bond_port(dev);
	int r;
	// none of its ports can: on the wire, and nobody there
	if(!port)return 0;
	r=netdev_queue_xmit(port,frame,length);
	netdev_put(port);
	return r;
}

const net_device_ops link_bond_ops={
	.open=bond_open,
	.stop=bond_stop,
	.start_xmit=bond_xmit,
	.set_mtu=link_set_mtu,
	.set_mac_address=link_set_address,
};
