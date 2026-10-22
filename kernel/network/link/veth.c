/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * dummy, which takes what is sent and drops it, and veth, a pair whose
 * every frame sent on one end arrives on the other, up while both ends are.
 */
#define TAG "link"
#include"link-private.h"

static int dummy_open(net_device*dev){
	return netdev_set_carrier(dev,true);
}

static int dummy_stop(net_device*dev){
	return netdev_set_carrier(dev,false);
}

// sent, as far as anyone sending can tell, and gone
static int dummy_xmit(net_device*dev,const void*frame,size_t length){
	(void)dev;(void)frame;(void)length;
	return 0;
}

int link_set_mtu(net_device*dev,uint32_t mtu){
	(void)dev;
	return mtu>=ETH_MIN_MTU&&mtu<=ETH_MAX_MTU?0:EINVAL;
}

int link_set_address(net_device*dev,const void*address,size_t length){
	(void)dev;
	return length==ETH_ALEN&&ethernet_address_valid(address)?0:EINVAL;
}

const net_device_ops link_dummy_ops={
	.open=dummy_open,
	.stop=dummy_stop,
	.start_xmit=dummy_xmit,
	.set_mtu=link_set_mtu,
	.set_mac_address=link_set_address,
};

// the other end, held, NULL once the pair is being taken apart
static net_device*peer_of(net_device*dev){
	net_device*peer;
	spinlock_lock(&link_peer_lock);
	peer=link_of(dev)->peer?netdev_get(link_of(dev)->peer):NULL;
	spinlock_unlock(&link_peer_lock);
	return peer;
}

static bool up(net_device*dev){
	net_device_info info;
	return !netdev_get_info(dev,&info)&&(info.flags&NETDEV_F_UP);
}

// the link is there while both ends are up
static int veth_open(net_device*dev){
	net_device*peer=peer_of(dev);
	if(peer&&up(peer)){
		(void)netdev_set_carrier(peer,true);
		(void)netdev_set_carrier(dev,true);
	}
	if(peer)netdev_put(peer);
	return 0;
}

static int veth_stop(net_device*dev){
	net_device*peer=peer_of(dev);
	(void)netdev_set_carrier(dev,false);
	if(peer){
		(void)netdev_set_carrier(peer,false);
		netdev_put(peer);
	}
	return 0;
}

static int veth_xmit(net_device*dev,const void*frame,size_t length){
	net_device*peer=peer_of(dev);
	// the other end down or gone: on the wire, and nobody there
	if(peer&&up(peer)){
		// coming round again in a loop of links: dropped there
		if(link_nest_enter()){
			(void)ethernet_receive(peer,frame,length);
			link_nest_leave();
		}else netdev_account_rx_error(peer);
	}
	if(peer)netdev_put(peer);
	return 0;
}

const net_device_ops link_veth_ops={
	.open=veth_open,
	.stop=veth_stop,
	.start_xmit=veth_xmit,
	.set_mtu=link_set_mtu,
	.set_mac_address=link_set_address,
};
