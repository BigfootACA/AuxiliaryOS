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
#include<kernel/ipc/ipcbus.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ethernet.h>

typedef enum link_kind{
	LINK_DUMMY,
	LINK_VETH,
	LINK_VLAN,
	LINK_BRIDGE,
	LINK_BOND,
	LINK_KINDS,
}link_kind;

typedef enum link_bond_mode{
	LINK_BOND_ACTIVE_BACKUP,
	LINK_BOND_ROUND_ROBIN,
}link_bond_mode;

// ports a master has at most
#define LINK_PORTS_MAX 64
// frames handed on in software, within one another, at most, against links made into a loop
#define LINK_NEST_MAX 8

// what every link made here keeps in its device, after which its kind's own
typedef struct link_priv{
	link_kind kind;
	// veth: the other end, held, under link_peer_lock
	net_device*peer;
	// vlan: the interface it is tagged on, held, its id and priority
	net_device*lower;
	uint16_t vid;
	uint8_t priority;
	// what its kind keeps besides, link_alloc's extra bytes
	uint64_t own[];
}link_priv;

extern spinlock link_peer_lock;

static inline link_priv*link_of(net_device*dev){
	return netdev_priv(dev);
}

// an Ethernet device of kind named name with extra bytes of its kind's own, not yet registered; NULL with errno
extern net_device*link_alloc(link_kind kind,const char*name,const net_device_ops*ops,size_t extra);
// a locally administered address no other device is likely to have
extern void link_random_address(uint8_t address[ETH_ALEN]);
// one more frame handed on within this one: false, and it is not, past LINK_NEST_MAX
extern bool link_nest_enter(void);
extern void link_nest_leave(void);

extern const net_device_ops link_dummy_ops,link_veth_ops,link_vlan_ops,link_bridge_ops,link_bond_ops;
// any MTU Ethernet has, any address of one station
extern int link_set_mtu(net_device*dev,uint32_t mtu);
extern int link_set_address(net_device*dev,const void*address,size_t length);

// vlan.c: one made and noted as dev's, tagged id on lower; 0 or an errno, dev then the caller's still
extern int link_vlan_attach(net_device*dev,net_device*lower,uint16_t vid);
// taken off what it was tagged on, before it is taken apart
extern void link_vlan_detach(net_device*dev);
// what a vlan is tagged on, held, NULL when that has gone
extern net_device*link_vlan_lower(net_device*dev);
// the tag's priority code point, 0-7
extern uint8_t link_vlan_priority(net_device*dev);
extern void link_vlan_set_priority(net_device*dev,uint8_t priority);

// port.c: whether dev is a master, which cannot be a port
extern bool link_is_master(net_device*dev);
// the master dev is a port of, held, NULL for none
extern net_device*link_port_master(net_device*dev);
// dev made a port of master: 0, EBUSY when it is another's already, ELOOP for a master
extern int link_port_add(net_device*master,net_device*dev);
// dev no port any more: 0, ENOENT when it was not one
extern int link_port_remove(net_device*dev);
// all of master's ports let go, before it is taken apart
extern void link_ports_release(net_device*master);
// master's ports, held, at most max in out; how many
extern size_t link_ports(net_device*master,net_device**out,size_t max);

// bridge.c: the bytes a bridge keeps of its own
extern const size_t link_bridge_size;
// a frame that came in on port, the bridge's to pass on and take: its status
extern int link_bridge_receive(
	net_device*master,net_device*port,const void*frame,size_t length,
	const net_packet_info*info
);
// what was heard on port forgotten, as it is a port no more
extern void link_bridge_port_gone(net_device*master,net_device*port);
// everything forgotten and nothing more learned, as it is taken apart
extern void link_bridge_fini(net_device*dev);
// [{address, port, age-ms}] of what it has heard where
extern int link_bridge_fdb(net_device*dev,ipcbus_writer*w);

// bond.c: the bytes a bond keeps of its own
extern const size_t link_bond_size;
// active-backup, round-robin, or NULL for active-backup: 0, or EINVAL for none of them
extern int link_bond_mode_parse(const char*name,link_bond_mode*mode);
extern void link_bond_init(net_device*dev,link_bond_mode mode);
extern const char*link_bond_mode_name(net_device*dev);
// active-backup: the port it sends on, its name in name, NULL for none
extern const char*link_bond_active(net_device*dev,char name[NETDEV_NAME_LEN]);
// a frame that came in on port, the bond's to take or the backup's to drop: its status
extern int link_bond_receive(
	net_device*master,net_device*port,const void*frame,size_t length,
	const net_packet_info*info
);
// port no port any more: another is chosen if it was the one
extern void link_bond_port_gone(net_device*master,net_device*port);
#endif
