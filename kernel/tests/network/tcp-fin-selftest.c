// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>
#include "../../network/tcp/tcp-private.h"
#undef TAG
#define TAG "tcp-fin-test"

static unsigned int checks, failures;

static void fin_check(bool condition, const char *message)
{
	checks++;
	if (!condition) {
		failures++;
		log_error("TCP shutdown: %s", message);
	}
}

static int tcp_fin_selftest(void)
{
	static const uint8_t payload[] = "pending TCP tail";
	inet_flow flow = { 0 };

	checks = failures = 0;
	inet_address_set_ipv4(&flow.local.address, htonl(0x7f000001));
	inet_address_set_ipv4(&flow.remote.address, htonl(0x7f000002));
	flow.local.port = htons(65001);
	flow.remote.port = htons(65002);
	for (unsigned int cork = 0; cork < 2; cork++) {
		tcp_endpoint *endpoint = tcp_endpoint_new(NULL, AF_INET);
		tcp_tx_segment *tail = tcp_segment_new(&flow, 100, 500,
						       TH_ACK | TH_PUSH, 65535, 0,
						       payload, sizeof(payload));
		tcp_tx_segment *fin = NULL;
		int status;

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
		endpoint->cork = cork;
		tail->corked = cork;
		tail->nagle_pending = !cork;
		tcp_tx_queue_locked(endpoint, tail);
		spinlock_unlock(&endpoint->lock);
		status = tcp_send_fin(endpoint);
		mutex_unlock(&endpoint->send_lock);
		fin_check(!status && tail->transmitted && !tail->nagle_pending &&
			  !tail->corked && !endpoint->notsent_bytes && endpoint->fin_sent,
			  "flush Nagle and corked data before FIN output");
		if (endpoint->retransmit.tail)
			fin = container_of(endpoint->retransmit.tail, tcp_tx_segment, node);
		fin_check(fin && fin != tail && fin->transmitted && (fin->flags & TH_FIN) &&
			  fin->sequence == tail->end_sequence &&
			  endpoint->retransmit.head == &tail->node,
			  "retain payload then FIN in sequence order");
		tcp_tx_put(tail);
		tcp_endpoint_put(endpoint);
	}
	log_info("TCP shutdown ordering self test done: %u checks, %u failures", checks, failures);
	return failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(tcp_fin, "tcp-fin", "TCP shutdown ordering", tcp_fin_selftest,
			SELFTEST_DEFAULT);
