/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_NETWORK_DHCP_H
#define _KERNEL_NETWORK_DHCP_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<linux/if_ether.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>

#define DHCP_DISCOVER 1U
#define DHCP_OFFER 2U
#define DHCP_REQUEST 3U
#define DHCP_ACK 5U
#define DHCP_NAK 6U
#define DHCP_DNS_MAX 3U

typedef enum dhcp_action_type{
	DHCP_ACTION_NONE,
	DHCP_ACTION_DISCOVER,
	DHCP_ACTION_REQUEST,
	DHCP_ACTION_RENEW,
	DHCP_ACTION_REBIND,
	DHCP_ACTION_CONFIGURE,
	DHCP_ACTION_RECONFIGURE,
	DHCP_ACTION_EXPIRE,
}dhcp_action_type;

typedef struct dhcp_action{
	dhcp_action_type type;
	net_device*dev;
	uint32_t xid;
	uint8_t hardware[ETH_ALEN];
	uint32_t offered_address;
	uint32_t netmask;
	uint32_t router;
	uint32_t server;
	uint32_t lease_seconds;
	uint32_t renew_seconds;
	uint32_t rebind_seconds;
	uint32_t previous_address;
	uint32_t previous_netmask;
	uint32_t previous_router;
	uint32_t dns[DHCP_DNS_MAX];
	size_t dns_count;
	uint32_t previous_dns[DHCP_DNS_MAX];
	size_t previous_dns_count;
	uint64_t lease_id;
	bool address_owned;
	bool default_route_owned;
	bool previous_address_owned;
	bool previous_default_route_owned;
}dhcp_action;

typedef struct dhcp_lease{
	uint32_t xid;
	uint8_t hardware[ETH_ALEN];
	uint8_t message_type;
	uint32_t offered_address;
	uint32_t netmask;
	uint32_t router;
	uint32_t server;
	uint32_t dns[DHCP_DNS_MAX];
	size_t dns_count;
	uint32_t lease_seconds;
	uint32_t renew_seconds;
	uint32_t rebind_seconds;
	bool has_netmask;
	bool has_router;
	bool has_dns;
	bool has_lease;
	bool has_renew;
	bool has_rebind;
}dhcp_lease;

extern int dhcp_packet_register(void);
extern int dhcp_send(const dhcp_action*action,uint8_t message_type);
extern bool dhcp_client_receive(net_device*dev,const dhcp_lease*lease);
extern int dhcp_lease_configure(dhcp_action*action,ipv4_address_info*address);
extern int dhcp_lease_reconfigure(dhcp_action*action,ipv4_address_info*address);
extern void dhcp_lease_expire(const dhcp_action*action);

#endif
