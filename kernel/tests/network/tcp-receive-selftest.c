// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include <net/if_arp.h>
#include <kernel/tests/selftest.h>
#include <kernel/net/ipv4.h>
#include "../../network/tcp/tcp-private.h"
#undef TAG
#define TAG "tcp-receive-test"

struct receive_capture {
	tcp_sack_block blocks[TCP_SACK_BLOCK_MAX];
	size_t sack_count;
	uint32_t ack;
	unsigned int count;
};

static unsigned int checks, failures;
static uint8_t payload[3000], output[3000];

static void receive_check(bool condition, const char *message)
{
	checks++;
	if (!condition) {
		failures++;
		log_error("TCP receive: %s", message);
	}
}

static int receive_xmit(net_device *dev, const void *packet, size_t length)
{
	struct receive_capture *capture = netdev_priv(dev);
	const uint8_t *ip = packet, *tcp;
	uint32_t ack;
	size_t ip_length, tcp_length;

	if (length < 20 || ip[9] != IPPROTO_TCP)
		return 0;
	ip_length = (ip[0] & 15) * 4;
	if (ip_length < 20 || ip_length > length || length - ip_length < 20)
		return EINVAL;
	tcp = ip + ip_length;
	if (((unsigned int)tcp[0] << 8 | tcp[1]) != 65011 ||
	    ((unsigned int)tcp[2] << 8 | tcp[3]) != 65012)
		return 0;
	tcp_length = (tcp[12] >> 4) * 4;
	if (tcp_length < 20 || tcp_length > length - ip_length)
		return EINVAL;
	memcpy(&ack, tcp + 8, sizeof(ack));
	capture->ack = ntohl(ack);
	capture->sack_count = tcp_parse_sack_blocks(tcp + 20, tcp_length - 20,
						   capture->blocks, TCP_SACK_BLOCK_MAX);
	capture->count++;
	return 0;
}

static const net_device_ops receive_net_ops = { .start_xmit = receive_xmit };

static int receive_input(tcp_endpoint *endpoint, uint32_t base,
			 size_t offset, size_t length, uint8_t flags)
{
	for (size_t i = 0; i < length; i++)
		payload[i] = (uint8_t)(offset + i);
	return tcp_input_endpoint(endpoint, base + offset, 100, TH_ACK | flags,
				 65535, 1460, TCP_WINDOW_SCALE_NONE, false,
				 NULL, 0, 0, payload, length, 0);
}

static void receive_read(socket *owner, size_t offset, size_t length)
{
	tcp_endpoint *endpoint = owner->private;
	socket_iovec iov = { .base = (uintn_t)output, .length = length };
	socket_message message = {
		.iov = &iov, .iov_count = 1, .length = length,
		.flags = MSG_DONTWAIT,
	};
	size_t received = 0;
	bool matches = true;
	int status = tcp_recvmsg(owner, &message, &received);

	for (size_t i = 0; i < received; i++)
		if (output[i] != (uint8_t)(offset + i))
			matches = false;
	receive_check(!status && received == length && matches &&
		      !endpoint->receive_bytes && !endpoint->receive_charge,
		      "read the complete contiguous prefix and release its allocation charge");
}

static void receive_pressure_case(const inet_flow *flow, uint32_t base,
				  struct receive_capture *capture, unsigned int mode)
{
	socket owner = { .domain = AF_INET, .type = SOCK_STREAM, .protocol = IPPROTO_TCP };
	tcp_endpoint *endpoint;
	size_t prefix = 4096 - 1000 - 1460 - 3 * sizeof(tcp_rx_chunk);
	size_t gap = mode == 1 ? 2 : 1;
	unsigned int before;

	spinlock_init(&owner.lock);
	endpoint = tcp_endpoint_new(&owner, AF_INET);
	receive_check(endpoint != NULL, "allocate an isolated receive endpoint");
	if (!endpoint)
		return;
	owner.private = endpoint;
	endpoint->flow = *flow;
	endpoint->state = TCP_ESTABLISHED;
	endpoint->snd_una = endpoint->snd_nxt = 100;
	endpoint->rcv_nxt = base;
	endpoint->receive_limit = 4096;
	endpoint->window_clamp = 0;
	endpoint->sack_enabled = true;
	endpoint->hop_limit = 64;
	if (mode == 3) {
		receive_check(!receive_input(endpoint, base, 0, 3000, TH_PUSH) &&
			      !receive_input(endpoint, base, 3001, 500, 0),
			      "queue readable data and a later out-of-order segment");
		before = endpoint->out_of_order_charge;
		receive_check(!receive_input(endpoint, base, 3000, 1100, 0) &&
			      endpoint->rcv_nxt == base + 3000 &&
			      endpoint->receive_bytes == 3000 &&
			      endpoint->out_of_order_charge == before,
			      "retain queued data when pruning cannot fit the incoming allocation");
		receive_read(&owner, 0, 3000);
		receive_check(!receive_input(endpoint, base, 3000, 1, 0) &&
			      endpoint->rcv_nxt == base + 3501 &&
			      !endpoint->out_of_order_charge,
			      "fill a gap without pruning when memory is available");
		receive_read(&owner, 3000, 501);
		goto release;
	}
	receive_check(!receive_input(endpoint, base, 1500, 1000, 0) &&
		      !receive_input(endpoint, base, gap, 1460, 0) &&
		      !receive_input(endpoint, base, gap + 1460, 1460, 0),
		      "queue reordered segments through actual TCP input");
	receive_check(!endpoint->receive_bytes && endpoint->out_of_order.count == 3 &&
		      !tcp_receive_window_bytes_locked(endpoint) &&
		      endpoint->out_of_order_charge == 3920 + 3 * sizeof(tcp_rx_chunk),
		      "retain full allocation charges after trimming a segment");
	before = endpoint->out_of_order_charge;
	receive_check(!receive_input(endpoint, base, 0, 0, 0) &&
		      !receive_input(endpoint, base, 2, 1, 0) &&
		      !receive_input(endpoint, base, 0, 0, TH_FIN) &&
		      endpoint->out_of_order_charge == before && !endpoint->peer_fin,
		      "avoid pruning for ACKs, out-of-order data and a FIN outside the window");
	tcp_dsack_record_locked(endpoint, base + 1500, base + 1600);
	before = capture->count;
	if (mode == 1) {
		receive_check(!receive_input(endpoint, base, 0, 1, 0) &&
			      endpoint->rcv_nxt == base + 1 &&
			      endpoint->out_of_order_bytes == prefix - 2 &&
			      endpoint->out_of_order.count == 2,
			      "retain nearer out-of-order data when pruning the farthest segment");
		receive_check(capture->count > before && capture->ack == base + 1 &&
			      capture->sack_count == 1 && capture->blocks[0].left == base + 2 &&
			      capture->blocks[0].right == (uint32_t)(base + prefix) &&
			      endpoint->receive_sack_generation == 3 &&
			      !endpoint->duplicate_sack_valid,
			      "advertise surviving SACK ranges with their original recency");
		receive_read(&owner, 0, 1);
		receive_check(!receive_input(endpoint, base, 1, 1, 0) &&
			      endpoint->rcv_nxt == (uint32_t)(base + prefix) &&
			      !endpoint->out_of_order_charge,
			      "promote retained segments after filling the next one-byte gap");
		receive_read(&owner, 1, prefix - 1);
		goto retransmit;
	}
	if (mode == 2) {
		receive_check(!receive_input(endpoint, base, 0, 1, TH_FIN) &&
			      endpoint->rcv_nxt == base + 2 && endpoint->peer_fin &&
			      endpoint->receive_bytes == 1 &&
			      !endpoint->out_of_order_bytes && !endpoint->out_of_order_charge,
			      "discard pruned and post-FIN segments while retaining the final byte");
		prefix = 1;
	} else {
		receive_check(!receive_input(endpoint, base, 0, 1, 0) &&
			      endpoint->rcv_nxt == (uint32_t)(base + prefix) &&
			      endpoint->receive_bytes == prefix &&
			      !endpoint->out_of_order_bytes && !endpoint->out_of_order_charge,
			      "prune the farthest segment so a one-byte gap can advance a zero window");
	}
	receive_check(capture->count > before &&
		      capture->ack == (uint32_t)(base + prefix + (mode == 2)) &&
		      !capture->sack_count &&
		      !endpoint->duplicate_sack_valid,
		      "immediately ACK progress without SACK or DSACK for discarded data");
	receive_read(&owner, 0, prefix);
	if (mode == 2)
		goto release;
 retransmit:
	receive_check(!receive_input(endpoint, base, prefix, 2500 - prefix, TH_PUSH) &&
		      endpoint->rcv_nxt == base + 2500,
		      "accept retransmitted data after the reader releases memory");
	receive_read(&owner, prefix, 2500 - prefix);
 release:
	tcp_endpoint_put(endpoint);
}

static int tcp_receive_selftest(void)
{
	inet_flow flow = { 0 };
	net_device *dev = netdev_alloc(sizeof(struct receive_capture),
				       "tcprxt%d", &receive_net_ops);
	uint32_t local = htonl(0xcb007111);
	bool registered = false, addressed = false;

	checks = failures = 0;
	receive_check(dev != NULL, "allocate an isolated receive ACK device");
	if (!dev)
		goto finish;
	dev->type = ARPHRD_LOOPBACK;
	dev->flags |= NETDEV_F_LOOPBACK;
	registered = !netdev_register(dev);
	if (registered && !netdev_set_up(dev, true))
		addressed = !ipv4_address_add(dev, local, htonl(0xffffff00), htonl(0xcb0071ff));
	receive_check(registered && addressed, "configure an isolated receive ACK route");
	if (!addressed)
		goto release;
	inet_address_set_ipv4(&flow.local.address, local);
	inet_address_set_ipv4(&flow.remote.address, htonl(0xcb007112));
	flow.local.port = htons(65011);
	flow.remote.port = htons(65012);
	flow.local.ifindex = dev->ifindex;
	receive_pressure_case(&flow, 1000, netdev_priv(dev), 0);
	receive_pressure_case(&flow, UINT32_MAX - 1000, netdev_priv(dev), 0);
	receive_pressure_case(&flow, 1000, netdev_priv(dev), 1);
	receive_pressure_case(&flow, 1000, netdev_priv(dev), 2);
	receive_pressure_case(&flow, 1000, netdev_priv(dev), 3);
 release:
	if (addressed)
		(void)ipv4_address_delete(dev, local);
	if (registered)
		receive_check(!netdev_unregister(dev), "release the isolated receive ACK route");
	netdev_put(dev);
 finish:
	log_info("TCP receive progress RAM self test done: %u checks, %u failures",
		 checks, failures);
	return failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(tcp_receive, "tcp-receive", "TCP receive memory progress",
			tcp_receive_selftest, SELFTEST_DEFAULT);
