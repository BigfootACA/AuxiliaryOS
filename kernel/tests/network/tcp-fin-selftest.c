// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include <net/if_arp.h>
#include <kernel/tests/selftest.h>
#include <kernel/net/ipv4.h>
#include "../../network/tcp/tcp-private.h"
#undef TAG
#define TAG "tcp-fin-test"

struct fin_packet {
	uint32_t sequence;
	size_t length;
	uint8_t flags;
	uint8_t payload[32];
};

struct fin_capture {
	struct fin_packet packets[4];
	unsigned int count;
	unsigned int fail_next;
	bool invalid;
};

static unsigned int checks, failures;

static void fin_check(bool condition, const char *message)
{
	checks++;
	if (!condition) {
		failures++;
		log_error("TCP shutdown: %s", message);
	}
}

static int fin_xmit(net_device *dev, const void *packet, size_t length)
{
	struct fin_capture *capture = netdev_priv(dev);
	const uint8_t *bytes = packet, *tcp;
	struct fin_packet *record;
	uint32_t sequence;
	size_t ip_length, tcp_length, payload;

	if (length < 20 || bytes[9] != IPPROTO_TCP)
		return 0;
	ip_length = (bytes[0] & 15) * 4;
	if (ip_length < 20 || ip_length > length || length - ip_length < 20)
		return EINVAL;
	tcp = bytes + ip_length;
	if (((unsigned int)tcp[0] << 8 | tcp[1]) != 65001 ||
	    ((unsigned int)tcp[2] << 8 | tcp[3]) != 65002)
		return 0;
	if (capture->fail_next) {
		capture->fail_next--;
		return EAGAIN;
	}
	tcp_length = (tcp[12] >> 4) * 4;
	if (tcp_length < 20 || tcp_length > length - ip_length || capture->count == 4) {
		capture->invalid = true;
		return EINVAL;
	}
	payload = length - ip_length - tcp_length;
	record = &capture->packets[capture->count++];
	memcpy(&sequence, tcp + 4, sizeof(sequence));
	record->sequence = ntohl(sequence);
	record->flags = tcp[13];
	record->length = payload;
	if (payload <= sizeof(record->payload))
		memcpy(record->payload, tcp + tcp_length, payload);
	else
		capture->invalid = true;
	return 0;
}

static const net_device_ops fin_net_ops = { .start_xmit = fin_xmit };

/* The peer acknowledges the FIN and is never heard of again. */
static void fin_keepalive_case(const inet_flow *flow, struct fin_capture *capture)
{
	tcp_endpoint *endpoint = tcp_endpoint_new(NULL, AF_INET);
	uint64_t end;
	int status;

	memzero(capture, sizeof(*capture));
	fin_check(endpoint, "allocate a half closed endpoint");
	if (!endpoint)
		return;
	(void)mutex_lock_uninterruptible(&endpoint->send_lock);
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&endpoint->lock);
	endpoint->flow = *flow;
	endpoint->state = TCP_ESTABLISHED;
	endpoint->snd_una = endpoint->snd_nxt = 100;
	endpoint->rcv_nxt = 500;
	endpoint->snd_wnd = endpoint->congestion_window = 65535;
	endpoint->hop_limit = 64;
	endpoint->keepalive = true;
	endpoint->keepalive_idle = endpoint->keepalive_interval = 1;
	endpoint->keepalive_count = 1;
	tcp_table_insert_locked(endpoint);
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	status = tcp_send_fin(endpoint);
	tcp_send_unlock(endpoint);
	fin_check(!status && endpoint->state == TCP_FIN_WAIT1, "send a FIN with keepalive enabled");
	status = tcp_input_endpoint(endpoint, 500, 101, TH_ACK, 65535, 0,
				    TCP_WINDOW_SCALE_NONE, false, NULL, 0, 0, NULL, 0, 0);
	fin_check(!status && endpoint->state == TCP_FIN_WAIT2, "take in the ACK of the FIN");
	end = timer_read_milliseconds() + 8000;
	spinlock_lock(&endpoint->lock);
	while (!endpoint->closed) {
		uint64_t now = timer_read_milliseconds();

		if (now >= end)
			break;
		(void)wait_queue_wait_guarded_timeout(&endpoint->state_wait, &endpoint->lock,
						      end - now);
	}
	fin_check(endpoint->closed && endpoint->error == ETIMEDOUT,
		  "end a half closed connection whose peer is gone");
	spinlock_unlock(&endpoint->lock);
	fin_check(capture->count >= 2 && capture->packets[1].sequence == 100 &&
		  !capture->packets[1].length && capture->packets[1].flags == TH_ACK,
		  "probe the peer of a half closed connection");
	tcp_table_remove(endpoint);
	tcp_endpoint_put(endpoint);
}

static int tcp_fin_selftest(void)
{
	static const uint8_t payload[] = "pending TCP tail";
	inet_flow flow = { 0 };
	net_device *dev = netdev_alloc(sizeof(struct fin_capture), "tcpfint%d", &fin_net_ops);
	struct fin_capture *capture;
	uint32_t local = htonl(0xcb007101);
	bool registered = false, addressed = false;

	checks = failures = 0;
	fin_check(dev != NULL, "allocate an isolated TCP transmit device");
	if (!dev)
		goto finish;
	dev->type = ARPHRD_LOOPBACK;
	dev->flags |= NETDEV_F_LOOPBACK;
	registered = !netdev_register(dev);
	if (registered && !netdev_set_up(dev, true))
		addressed = !ipv4_address_add(dev, local, htonl(0xffffff00), htonl(0xcb0071ff));
	fin_check(registered && addressed, "configure an isolated TCP transmit route");
	if (!addressed)
		goto release;
	capture = netdev_priv(dev);
	inet_address_set_ipv4(&flow.local.address, local);
	inet_address_set_ipv4(&flow.remote.address, htonl(0xcb007102));
	flow.local.port = htons(65001);
	flow.remote.port = htons(65002);
	flow.local.ifindex = dev->ifindex;
	for (unsigned int mode = 0; mode < 3; mode++) {
		tcp_endpoint *endpoint = tcp_endpoint_new(NULL, AF_INET);
		tcp_tx_segment *tail = tcp_segment_new(&flow, 100, 500,
						       TH_ACK | TH_PUSH, 65535, 0,
						       payload, sizeof(payload));
		int status;

		memzero(capture, sizeof(*capture));
		fin_check(endpoint && tail, "allocate a deferred tail and endpoint");
		if (!endpoint || !tail) {
			if (endpoint)
				tcp_endpoint_put(endpoint);
			if (tail)
				tcp_tx_put(tail);
			continue;
		}
		(void)mutex_lock_uninterruptible(&endpoint->send_lock);
		spinlock_lock(&endpoint->lock);
		endpoint->flow = flow;
		endpoint->state = TCP_ESTABLISHED;
		endpoint->snd_una = endpoint->snd_nxt = 100;
		endpoint->rcv_nxt = 500;
		endpoint->snd_wnd = endpoint->congestion_window = 65535;
		endpoint->hop_limit = 64;
		endpoint->cork = mode == 1;
		tail->corked = mode == 1;
		tail->nagle_pending = mode != 1;
		tcp_tx_queue_locked(endpoint, tail);
		spinlock_unlock(&endpoint->lock);
		capture->fail_next = mode == 2;
		status = tcp_send_fin(endpoint);
		if (mode == 2) {
			fin_check(!status && !endpoint->fin_sent && endpoint->fin_pending &&
				  endpoint->notsent_bytes == sizeof(payload) && !capture->count,
				  "defer FIN while earlier payload needs an output retry");
			status = tcp_retransmit_output(endpoint, tail);
			tcp_tx_initial_output_result(endpoint, tail, status);
			if (!status)
				status = tcp_send_fin(endpoint);
		} else {
			fin_check(!status && tail->transmitted && !endpoint->notsent_bytes &&
				  endpoint->fin_sent, "flush Nagle and corked tails before FIN");
		}
		mutex_unlock(&endpoint->send_lock);
		fin_check(!status && !capture->invalid && capture->count == 2 &&
			  capture->packets[0].sequence == 100 &&
			  capture->packets[0].length == sizeof(payload) &&
			  !(capture->packets[0].flags & TH_FIN) &&
			  !memcmp(capture->packets[0].payload, payload, sizeof(payload)) &&
			  capture->packets[1].sequence == 100 + sizeof(payload) &&
			  !capture->packets[1].length && (capture->packets[1].flags & TH_FIN),
			  "capture complete payload before FIN on the actual IPv4 output path");
		tcp_tx_put(tail);
		tcp_endpoint_put(endpoint);
	}
	fin_keepalive_case(&flow, capture);
 release:
	if (addressed)
		(void)ipv4_address_delete(dev, local);
	if (registered)
		fin_check(!netdev_unregister(dev), "release the isolated TCP transmit route");
	netdev_put(dev);
 finish:
	log_info("TCP shutdown ordering RAM self test done: %u checks, %u failures", checks, failures);
	return failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(tcp_fin, "tcp-fin", "TCP shutdown ordering", tcp_fin_selftest,
			SELFTEST_DEFAULT);
