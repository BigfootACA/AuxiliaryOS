// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "network-selftest"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/udp.h>
#include<linux/if_ether.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include"network-selftest-private.h"

struct review_b6_capture {
	uint8_t packet[512];
	size_t length;
	unsigned int count;
};

static int review_b6_xmit(net_device *dev, const void *packet, size_t length)
{
	struct review_b6_capture *capture = netdev_priv(dev);

	if (!capture || !packet || length > sizeof(capture->packet))
		return 0;
	memcpy(capture->packet, packet, length);
	capture->length = length;
	capture->count++;
	return 0;
}

static const net_device_ops review_b6_ops = {
	.start_xmit = review_b6_xmit,
};

static int review_b6_ipv4_martian(void)
{
	const uint32_t local = htonl(UINT32_C(0xc6336401));
	const uint32_t peer = htonl(UINT32_C(0xc6336402));
	const uint32_t loopback = htonl(INADDR_LOOPBACK);
	const in_port_t port = htons(42120);
	struct {
		struct iphdr ip;
		uint8_t payload[sizeof(struct udphdr) + 4];
	} packet = { 0 };
	struct udphdr *udp = (struct udphdr *)packet.payload;
	net_device *dev = NULL;
	file *receiver = NULL;
	struct sockaddr_in bind_address = {
		.sin_family = AF_INET,
		.sin_port = port,
		.sin_addr = { .s_addr = loopback },
	};
	socket_address address = { .length = sizeof(bind_address) };
	inet_flow flow = { 0 };
	uint16_t checksum = 0;
	int failed = 0, r;
	bool registered = false, address_added = false;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	dev = netdev_alloc(sizeof(struct review_b6_capture), "b6m0",
			   &review_b6_ops);
	check(dev != NULL, "allocate a non-loopback IPv4 ingress interface");
	if (!dev)
		goto done;
	dev->type = ARPHRD_ETHER;
	registered = netdev_register(dev) == 0;
	check(registered, "register a non-loopback IPv4 ingress interface");
	if (!registered)
		goto done;
	check(netdev_set_mtu(dev, 1500) == 0 && netdev_set_up(dev, true) == 0,
	      "bring up the non-loopback IPv4 ingress interface");
	address_added =
		ipv4_address_add(dev, local, htonl(UINT32_C(0xffffff00)), 0) == 0;
	check(address_added, "assign the non-loopback IPv4 ingress address");
	if (!address_added)
		goto done;
	check(socket_create_file(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0,
				 &receiver) == 0,
	      "create a loopback-only UDP receiver");
	if (!receiver)
		goto done;
	memcpy(address.data, &bind_address, sizeof(bind_address));
	check(socket_bind(socket_from_file(receiver), &address) == 0,
	      "bind a UDP receiver to the loopback address");
	packet.ip.version = IPVERSION;
	packet.ip.ihl = sizeof(packet.ip) / 4U;
	packet.ip.tot_len = htons(sizeof(packet));
	packet.ip.ttl = IPDEFTTL;
	packet.ip.protocol = IPPROTO_UDP;
	packet.ip.saddr = peer;
	packet.ip.daddr = loopback;
	packet.ip.check = internet_checksum(&packet.ip, sizeof(packet.ip));
	udp->source = htons(42121);
	udp->dest = port;
	udp->len = htons(sizeof(packet.payload));
	memcpy(packet.payload + sizeof(*udp), "B6L2", 4);
	inet_address_set_ipv4(&flow.local.address, peer);
	inet_address_set_ipv4(&flow.remote.address, loopback);
	r = inet_flow_checksum(&flow, IPPROTO_UDP, udp,
			       sizeof(packet.payload), &checksum);
	udp->check = checksum ?: UINT16_MAX;
	check(r == 0, "checksum the loopback-addressed ingress datagram");
	r = netdev_receive(dev, ETH_P_IP, &packet, sizeof(packet));
	check(r == EPROTO, "drop 127/8 input on a non-loopback interface");

done:
	if (receiver)
		file_unref(receiver);
	if (address_added)
		(void)ipv4_address_delete(dev, local);
	if (registered)
		(void)netdev_unregister(dev);
	if (dev)
		netdev_put(dev);
#undef check
	return failed ? EIO : 0;
}

int network_selftest_review_b6(void)
{
	int failed = 0;

	if (review_b6_ipv4_martian())
		failed++;
	return failed ? EIO : 0;
}
