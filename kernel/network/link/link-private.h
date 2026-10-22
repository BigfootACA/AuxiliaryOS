/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Links made in software, by whoever manages the network, on IPCBUS at
 * /kernel/network: what each kind keeps in its device, and what they share.
 */
#ifndef _KERNEL_NETWORK_LINK_PRIVATE_H
#define _KERNEL_NETWORK_LINK_PRIVATE_H
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ethernet.h>

typedef enum link_kind{
	LINK_DUMMY,
	LINK_VETH,
	LINK_VLAN,
	LINK_KINDS,
}link_kind;

// what every link made here keeps in its device, after which its kind's own
typedef struct link_priv{
	link_kind kind;
	// veth: the other end, held, under link_peer_lock
	net_device*peer;
	// vlan: the interface it is tagged on, held, and its id
	net_device*lower;
	uint16_t vid;
}link_priv;

extern spinlock link_peer_lock;

static inline link_priv*link_of(net_device*dev){
	return netdev_priv(dev);
}

// an Ethernet device of kind named name, not yet registered; NULL with errno
extern net_device*link_alloc(link_kind kind,const char*name,const net_device_ops*ops);
// a locally administered address no other device is likely to have
extern void link_random_address(uint8_t address[ETH_ALEN]);

extern const net_device_ops link_dummy_ops,link_veth_ops,link_vlan_ops;

// vlan.c: one made and noted as dev's, tagged id on lower; 0 or an errno, dev then the caller's still
extern int link_vlan_attach(net_device*dev,net_device*lower,uint16_t vid);
// taken off what it was tagged on, before it is taken apart
extern void link_vlan_detach(net_device*dev);
// what a vlan is tagged on, held, NULL when that has gone
extern net_device*link_vlan_lower(net_device*dev);
#endif
