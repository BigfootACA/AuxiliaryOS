// SPDX-License-Identifier: LGPL-3.0-or-later

#include<kernel/tests/selftest.h>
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
#include<kernel/task/task-api.h>
#include<kernel/task/fd.h>
#include<kernel/task/task.h>
#include<kernel/task/wait-event.h>
#include"../../../network/ipv4/ipv4-private.h"
#include"../../../network/ipv6/ipv6-private.h"
#include"../../../network/tcp/tcp-private.h"
#undef TAG
#include"../../../network/unix/unix-private.h"
#undef TAG
#define TAG "network-selftest"
#include"network-selftest-private.h"

struct review_b6_capture {
	uint8_t packet[512];
	size_t length;
	unsigned int count;
	bool block_xmit;
	bool xmit_entered;
	bool xmit_release;
};

static int review_b6_xmit(net_device *dev, const void *packet, size_t length)
{
	struct review_b6_capture *capture = netdev_priv(dev);

	if (!capture || !packet || length > sizeof(capture->packet))
		return 0;
	if (__atomic_load_n(&capture->block_xmit, __ATOMIC_ACQUIRE)) {
		__atomic_store_n(&capture->xmit_entered, true, __ATOMIC_RELEASE);
		while (!__atomic_load_n(&capture->xmit_release, __ATOMIC_ACQUIRE))
			task_msleep(1);
	}
	memcpy(capture->packet, packet, length);
	capture->length = length;
	capture->count++;
	return 0;
}

static const net_device_ops review_b6_ops = {
	.start_xmit = review_b6_xmit,
};

struct review_b6_open_state {
	tcp_endpoint *listener;
	inet_flow flow;
	uint32_t sequence;
	uint16_t window;
	bool started;
	bool finished;
	int result;
};

static int review_b6_open_worker(void *context)
{
	struct review_b6_open_state *state = context;

	state->result = tcp_passive_open(state->listener, &state->flow,
					 state->sequence, state->window,
					 TCP_MSS_DEFAULT, 0, false);
	__atomic_store_n(&state->finished, true, __ATOMIC_RELEASE);
	return 0;
}

struct review_b6_linger {
	socket sock;
	tcp_endpoint *endpoint;
	wait_queue done;
	bool finished;
	bool entered;
	int send_lock_result;
	int result;
};

static int review_b6_linger_worker(void *context)
{
	struct review_b6_linger *test = context;

	test->result = tcp_release(&test->sock);
	test->finished = true;
	wait_queue_wake_all(&test->done);
	return 0;
}

static void review_b6_linger_ready(tcp_endpoint *endpoint, void *context)
{
	struct review_b6_linger *test = context;

	test->send_lock_result = mutex_trylock(&endpoint->send_lock);
	if (!test->send_lock_result)
		mutex_unlock(&endpoint->send_lock);
	__atomic_store_n(&test->entered, true, __ATOMIC_RELEASE);
}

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

static int review_b6_tcp_linger(void)
{
	const uint32_t local = htonl(UINT32_C(0xc6336501));
	const uint32_t peer = htonl(UINT32_C(0xc6336502));
	struct review_b6_linger test = {
		.done = wait_queue_initiator("b6-linger"),
		.send_lock_result = ETIMEDOUT,
	};
	net_device *dev = NULL;
	task *worker = NULL;
	bool registered = false, address_added = false, entered = false;
	bool worker_started = false;
	int failed = 0, start_result;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	dev = netdev_alloc(sizeof(struct review_b6_capture), "b6t0",
			   &review_b6_ops);
	check(dev != NULL, "allocate a TCP linger test interface");
	if (!dev)
		goto done;
	dev->type = ARPHRD_LOOPBACK;
	dev->flags |= NETDEV_F_LOOPBACK;
	registered = netdev_register(dev) == 0;
	check(registered, "register a TCP linger test interface");
	if (!registered)
		goto done;
	check(netdev_set_mtu(dev, 1500) == 0 && netdev_set_up(dev, true) == 0,
	      "bring up the TCP linger test interface");
	address_added =
		ipv4_address_add(dev, local, htonl(UINT32_C(0xffffff00)), 0) == 0;
	check(address_added, "assign the TCP linger test address");
	if (!address_added)
		goto done;
	test.endpoint = tcp_endpoint_new(&test.sock, AF_INET);
	check(test.endpoint != NULL, "allocate a TCP linger endpoint");
	if (!test.endpoint)
		goto done;
	test.endpoint->test_linger_wait = review_b6_linger_ready;
	test.endpoint->test_linger_data = &test;
	spinlock_init(&test.sock.lock);
	test.sock.private = test.endpoint;
	test.sock.linger_on = true;
	test.sock.linger_ms = 300;
	inet_address_set_ipv4(&test.endpoint->flow.local.address, local);
	inet_address_set_ipv4(&test.endpoint->flow.remote.address, peer);
	test.endpoint->flow.local.port = htons(42130);
	test.endpoint->flow.remote.port = htons(42131);
	test.endpoint->bound = true;
	test.endpoint->state = TCP_ESTABLISHED;
	test.endpoint->snd_una = 1000;
	test.endpoint->snd_nxt = 1000;
	test.endpoint->rcv_nxt = 2000;
	test.endpoint->snd_wnd = TCP_MAXWIN;
	test.endpoint->local_mss = TCP_MSS_DEFAULT;
	test.endpoint->peer_mss = TCP_MSS_DEFAULT;
	test.endpoint->path_mss = TCP_MSS_DEFAULT;
	test.endpoint->congestion_window = TCP_MSS_DEFAULT * 10U;
	test.endpoint->slow_start_threshold = SIZE_MAX;
	test.endpoint->hop_limit = IPDEFTTL;
	tcp_endpoint_get(test.endpoint);
	worker = task_create_kernel_ex("b6-linger", review_b6_linger_worker,
				       &test, TASK_PRIORITY_DEFAULT, false);
	check(worker != NULL, "create a TCP linger close worker");
	if (!worker)
		goto done;
	start_result = task_start(worker);
	check(start_result == 0, "start a TCP linger close worker");
	if (start_result)
		goto done;
	worker_started = true;
	selftest_wait_while(!(entered = __atomic_load_n(&test.entered, __ATOMIC_ACQUIRE)))
		task_msleep(1);
	check(entered, "wait for the TCP linger FIN response");
	check(test.send_lock_result == 0,
	      "release the TCP send lock while SO_LINGER waits");
	check(!selftest_wait_event(&test.done, test.finished),
	      "complete the TCP linger close after its timeout");
	check(!test.result, "return from the timed TCP linger close cleanly");

done:
	if (worker && !worker_started)
		task_free(worker);
	else if (worker)
		(void)task_join(worker, NULL);
	if (test.endpoint) {
		tcp_endpoint_abort(test.endpoint, 0);
		tcp_endpoint_put(test.endpoint);
	}
	if (address_added)
		(void)ipv4_address_delete(dev, local);
	if (registered)
		(void)netdev_unregister(dev);
	if (dev)
		netdev_put(dev);
#undef check
	return failed ? EIO : 0;
}

#define REVIEW_B6_PORT_SOCKETS 16U

static int review_b6_random_ports(void)
{
	struct sockaddr_in bind_address = {
		.sin_family = AF_INET,
		.sin_port = 0,
		.sin_addr = { .s_addr = htonl(INADDR_LOOPBACK) },
	};
	socket_address address = { .length = sizeof(bind_address) };
	file **tcp = NULL;
	file **udp = NULL;
	uint16_t previous = 0;
	bool have_previous = false, tcp_sequential = true;
	bool udp_sequential = true;
	int failed = 0;

	tcp = zalloc(REVIEW_B6_PORT_SOCKETS * sizeof(*tcp));
	udp = zalloc(REVIEW_B6_PORT_SOCKETS * sizeof(*udp));
	NETWORK_SELFTEST_CHECK(failed, tcp && udp,
			       "allocate ephemeral-port test socket arrays");
	if (!tcp || !udp)
		goto done;
	memcpy(address.data, &bind_address, sizeof(bind_address));
	for (unsigned int i = 0; i < REVIEW_B6_PORT_SOCKETS; i++) {
		struct sockaddr_in name = { 0 };
		socket_address bound = { .length = sizeof(name) };
		in_port_t port;

		if (socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP,
				       &tcp[i]) ||
		    socket_bind(socket_from_file(tcp[i]), &address) ||
		    socket_getname(socket_from_file(tcp[i]), &bound, false)) {
			NETWORK_SELFTEST_CHECK(
				failed, false,
				"bind a TCP ephemeral-port test socket");
			break;
		}
		memcpy(&name, bound.data, sizeof(name));
		port = ntohs(name.sin_port);
		if (have_previous && (uint16_t)(previous + 1U) != port)
			tcp_sequential = false;
		previous = port;
		have_previous = true;
	}
	NETWORK_SELFTEST_CHECK(failed, !tcp_sequential,
			       "randomize TCP ephemeral ports");
	previous = 0;
	have_previous = false;
	for (unsigned int i = 0; i < REVIEW_B6_PORT_SOCKETS; i++) {
		struct sockaddr_in name = { 0 };
		socket_address bound = { .length = sizeof(name) };
		in_port_t port;

		if (socket_create_file(AF_INET, SOCK_DGRAM, 0, &udp[i]) ||
		    socket_bind(socket_from_file(udp[i]), &address) ||
		    socket_getname(socket_from_file(udp[i]), &bound, false)) {
			NETWORK_SELFTEST_CHECK(
				failed, false,
				"bind a UDP ephemeral-port test socket");
			break;
		}
		memcpy(&name, bound.data, sizeof(name));
		port = ntohs(name.sin_port);
		if (have_previous && (uint16_t)(previous + 1U) != port)
			udp_sequential = false;
		previous = port;
		have_previous = true;
	}
	NETWORK_SELFTEST_CHECK(failed, !udp_sequential,
			       "randomize UDP ephemeral ports");
done:
	if (tcp)
		for (unsigned int i = 0; i < REVIEW_B6_PORT_SOCKETS; i++)
			if (tcp[i])
				file_unref(tcp[i]);
	if (udp)
		for (unsigned int i = 0; i < REVIEW_B6_PORT_SOCKETS; i++)
			if (udp[i])
				file_unref(udp[i]);
	free(tcp);
	free(udp);
	return failed ? EIO : 0;
}

static int review_b6_tcp_isn(void)
{
	static const uint64_t first_key[2] = {
		UINT64_C(0x0123456789abcdef),
		UINT64_C(0xfedcba9876543210),
	};
	static const uint64_t second_key[2] = {
		UINT64_C(0x1111111111111111),
		UINT64_C(0x2222222222222222),
	};
	inet_flow flow = { 0 };
	uint32_t first, repeat, changed_nonce, changed_key, first_production;
	uint32_t second_production;
	int failed = 0;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	inet_address_set_ipv4(&flow.local.address, htonl(UINT32_C(0xc6336b01)));
	inet_address_set_ipv4(&flow.remote.address, htonl(UINT32_C(0xc6336b02)));
	flow.local.port = htons(42170);
	flow.remote.port = htons(42171);
	first = tcp_isn_compute_keyed(&flow, first_key, 123456, 0x1234);
	repeat = tcp_isn_compute_keyed(&flow, first_key, 123456, 0x1234);
	changed_nonce = tcp_isn_compute_keyed(&flow, first_key, 123456, 0x1235);
	changed_key = tcp_isn_compute_keyed(&flow, second_key, 123456, 0x1234);
	check(first == repeat, "make the keyed TCP ISN computation deterministic");
	check(changed_nonce != first, "mix the TCP ISN nonce into the keyed input");
	check(changed_key != first, "key the TCP ISN with the boot secret");
	first_production = tcp_new_isn(&flow);
	second_production = tcp_new_isn(&flow);
	check(first_production != second_production,
	      "give repeated TCP connections distinct initial sequences");

#undef check
	return failed ? EIO : 0;
}

static int review_b6_ipv4_identification(void)
{
	const uint32_t local = htonl(UINT32_C(0xc6336601));
	const uint32_t peer = htonl(UINT32_C(0xc6336602));
	struct udphdr udp = {
		.len = htons(sizeof(udp)),
	};
	struct review_b6_capture *capture;
	inet_flow flow = { .output_options = true,
		.pmtudisc = IP_PMTUDISC_DONT };
	net_device *dev = NULL;
	uint16_t previous = 0;
	bool registered = false, address_added = false, sequential = true;
	int failed = 0;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	dev = netdev_alloc(sizeof(struct review_b6_capture), "b6id0",
			   &review_b6_ops);
	check(dev != NULL, "allocate an IPv4 identification test interface");
	if (!dev)
		goto done;
	capture = netdev_priv(dev);
	dev->type = ARPHRD_LOOPBACK;
	dev->flags |= NETDEV_F_LOOPBACK;
	registered = netdev_register(dev) == 0;
	check(registered, "register an IPv4 identification test interface");
	if (!registered)
		goto done;
	check(netdev_set_mtu(dev, 1500) == 0 && netdev_set_up(dev, true) == 0,
	      "bring up the IPv4 identification test interface");
	address_added =
		ipv4_address_add(dev, local, htonl(UINT32_C(0xffffff00)), 0) == 0;
	check(address_added, "assign the IPv4 identification test address");
	if (!address_added)
		goto done;
	check(ipv4_output_ex(IPPROTO_UDP, local, peer, &udp, sizeof(udp),
			     IPDEFTTL, 0, true, false, false) == 0 &&
	      capture->length >= sizeof(struct iphdr),
	      "emit an atomic IPv4 identification test packet");
	if (capture->length >= sizeof(struct iphdr)) {
		const struct iphdr *header = (const struct iphdr *)capture->packet;

		check(header->frag_off == htons(IP_DF) && header->id == 0,
		      "atomic IPv4 output uses a fixed zero identification for GRO");
	}
	inet_address_set_ipv4(&flow.local.address, local);
	inet_address_set_ipv4(&flow.remote.address, peer);
	for (unsigned int i = 0; i < 16; i++) {
		const struct iphdr *header;
		uint16_t identification;

		if (ipv4_output_flow_loop(&flow, IPPROTO_UDP, &udp, sizeof(udp),
					  IPDEFTTL, true, false, false, false) ||
		    capture->length < sizeof(*header)) {
			check(false, "emit an IPv4 identification test packet");
			break;
		}
		header = (const struct iphdr *)capture->packet;
		identification = ntohs(header->id);
		if (i && (uint16_t)(previous + 1U) != identification)
			sequential = false;
		previous = identification;
	}
	check(!sequential, "randomize IPv4 identification values");

done:
	if (address_added)
		(void)ipv4_address_delete(dev, local);
	if (registered)
		(void)netdev_unregister(dev);
	if (dev)
		netdev_put(dev);
#undef check
	return failed ? EIO : 0;
}

static int review_b6_tcp_syn_flood(void)
{
	const uint32_t local = htonl(UINT32_C(0xc6336701));
	const uint32_t peer = htonl(UINT32_C(0xc6336702));
	const in_port_t local_port = htons(42140);
	struct review_b6_capture *capture;
	net_device *dev = NULL;
	socket sock = { 0 };
	tcp_endpoint *listener = NULL, *found = NULL;
	inet_flow last = { 0 };
	bool registered = false, address_added = false, released = false;
	int failed = 0;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	dev = netdev_alloc(sizeof(struct review_b6_capture), "b6s0",
			   &review_b6_ops);
	check(dev != NULL, "allocate a TCP SYN queue test interface");
	if (!dev)
		goto done;
	capture = netdev_priv(dev);
	dev->type = ARPHRD_LOOPBACK;
	dev->flags |= NETDEV_F_LOOPBACK;
	registered = netdev_register(dev) == 0;
	check(registered, "register a TCP SYN queue test interface");
	if (!registered)
		goto done;
	check(netdev_set_mtu(dev, 1500) == 0 && netdev_set_up(dev, true) == 0,
	      "bring up the TCP SYN queue test interface");
	address_added =
		ipv4_address_add(dev, local, htonl(UINT32_C(0xffffff00)), 0) == 0;
	check(address_added, "assign the TCP SYN queue test address");
	if (!address_added)
		goto done;
	listener = tcp_endpoint_new(&sock, AF_INET);
	check(listener != NULL, "allocate a TCP SYN queue listener");
	if (!listener)
		goto done;
	spinlock_init(&sock.lock);
	sock.private = listener;
	inet_address_set_ipv4(&listener->flow.local.address, local);
	listener->flow.local.port = local_port;
	listener->bind_address = listener->flow.local.address;
	listener->bound = true;
	listener->state = TCP_LISTEN;
	listener->backlog = 4;
	for (unsigned int index = 0; index < listener->backlog + 1U; index++) {
		inet_flow flow = { 0 };

		inet_address_set_ipv4(&flow.local.address, local);
		flow.local.port = local_port;
		inet_address_set_ipv4(
			&flow.remote.address,
			htonl(ntohl(peer) + index + 1U));
		flow.remote.port = htons((uint16_t)(43000U + index));
		check(!tcp_passive_open(listener, &flow, 1000U + index,
					TCP_MAXWIN, TCP_MSS_DEFAULT, 0, false),
		      "queue a TCP SYN in the bounded listener backlog");
		last = flow;
	}
	found = tcp_lookup_exact(&last, 0);
	check(found != NULL,
	      "admit a new TCP SYN after the embryonic queue fills");
	if (found)
		tcp_endpoint_put(found);
	check(!tcp_release(&sock), "release the TCP SYN queue listener");
	released = true;

done:
	if (listener && !released)
		(void)tcp_release(&sock);
	if (address_added)
		(void)ipv4_address_delete(dev, local);
	if (registered)
		(void)netdev_unregister(dev);
	if (dev)
		netdev_put(dev);
	(void)capture;
#undef check
	return failed ? EIO : 0;
}

static int review_b6_tcp_open_reference(void)
{
	const uint32_t local = htonl(UINT32_C(0xc6336703));
	const uint32_t peer = htonl(UINT32_C(0xc6336704));
	const in_port_t local_port = htons(42141);
	struct review_b6_open_state state = { 0 };
	net_device *dev = NULL;
	struct review_b6_capture *capture = NULL;
	socket sock = { 0 };
	tcp_endpoint *listener = NULL, *probe = NULL;
	task *worker = NULL;
	bool registered = false, address_added = false, released = false;
	int failed = 0;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	dev = netdev_alloc(sizeof(struct review_b6_capture), "b6s1",
			   &review_b6_ops);
	check(dev != NULL, "allocate a TCP passive-open reference interface");
	if (!dev)
		goto done;
	dev->type = ARPHRD_LOOPBACK;
	dev->flags |= NETDEV_F_LOOPBACK;
	registered = netdev_register(dev) == 0;
	check(registered, "register a TCP passive-open reference interface");
	if (!registered)
		goto done;
	check(netdev_set_mtu(dev, 1500) == 0 && netdev_set_up(dev, true) == 0,
	      "bring up the TCP passive-open reference interface");
	address_added =
		ipv4_address_add(dev, local, htonl(UINT32_C(0xffffff00)), 0) == 0;
	check(address_added, "assign the TCP passive-open reference address");
	if (!address_added)
		goto done;
	capture = netdev_priv(dev);
	listener = tcp_endpoint_new(&sock, AF_INET);
	check(listener != NULL, "allocate a TCP passive-open listener");
	if (!listener)
		goto done;
	spinlock_init(&sock.lock);
	sock.private = listener;
	inet_address_set_ipv4(&listener->flow.local.address, local);
	listener->flow.local.port = local_port;
	listener->bind_address = listener->flow.local.address;
	listener->bound = true;
	listener->state = TCP_LISTEN;
	listener->backlog = 1;
	state.listener = listener;
	state.sequence = 1000;
	state.window = TCP_MAXWIN;
	inet_address_set_ipv4(&state.flow.local.address, local);
	state.flow.local.port = local_port;
	inet_address_set_ipv4(&state.flow.remote.address, peer);
	state.flow.remote.port = htons(43010);
	__atomic_store_n(&capture->block_xmit, true, __ATOMIC_RELEASE);
	worker = task_create_kernel_ex("b6-passive-open",
				       review_b6_open_worker, &state,
				       TASK_PRIORITY_DEFAULT, false);
	check(worker != NULL, "create a TCP passive-open worker");
	if (!worker || task_start(worker)) {
		check(false, "start a TCP passive-open worker");
		goto done;
	}
	__atomic_store_n(&state.started, true, __ATOMIC_RELEASE);
	for (uint64_t deadline = timer_read_milliseconds() + 2000;
	     !__atomic_load_n(&capture->xmit_entered, __ATOMIC_ACQUIRE) &&
	     timer_read_milliseconds() < deadline;)
		task_msleep(1);
	check(__atomic_load_n(&capture->xmit_entered, __ATOMIC_ACQUIRE),
	      "observe the SYN-ACK transmit gate");
	if (!__atomic_load_n(&capture->xmit_entered, __ATOMIC_ACQUIRE))
		goto done;
	check(!__atomic_load_n(&state.finished, __ATOMIC_ACQUIRE),
	      "hold SYN-ACK output while the child is queued");
	probe = tcp_lookup_exact(&state.flow, 0);
	check(probe != NULL, "find the queued TCP child");
	check(!tcp_release(&sock),
	      "release the TCP passive-open listener during SYN-ACK output");
	released = true;
	check(probe && atomic_read(&probe->refs) == 2,
	      "hold the passive child across listener teardown");
	__atomic_store_n(&capture->xmit_release, true, __ATOMIC_RELEASE);
	for (uint64_t deadline = timer_read_milliseconds() + 2000;
	     !__atomic_load_n(&state.finished, __ATOMIC_ACQUIRE) &&
	     timer_read_milliseconds() < deadline;)
		task_msleep(1);
	check(__atomic_load_n(&state.finished, __ATOMIC_ACQUIRE),
	      "complete the SYN-ACK worker after teardown");

done:
	if (capture) {
		__atomic_store_n(&capture->xmit_release, true, __ATOMIC_RELEASE);
		__atomic_store_n(&capture->block_xmit, false, __ATOMIC_RELEASE);
	}
	if (worker) {
		while (task_join(worker, NULL) == EINTR)
			;
		worker = NULL;
		check(!state.result,
		      "complete the TCP SYN-ACK after listener teardown");
	}
	if (probe) {
		tcp_endpoint_put(probe);
		probe = NULL;
	}
	if (listener && !released)
		(void)tcp_release(&sock);
	if (address_added)
		(void)ipv4_address_delete(dev, local);
	if (registered)
		(void)netdev_unregister(dev);
	if (dev)
		netdev_put(dev);
#undef check
	return failed ? EIO : 0;
}

static int review_b6_tcp_mss(void)
{
	const uint32_t local = htonl(UINT32_C(0xc6336801));
	const uint32_t peer = htonl(UINT32_C(0xc6336802));
	const in_port_t local_port = htons(42150);
	struct review_b6_capture *capture;
	net_device *dev = NULL;
	socket listen_sock = { 0 };
	tcp_endpoint *listener = NULL, *child = NULL, *probe = NULL;
	inet_flow flow = { 0 }, probe_flow = { 0 };
	inet_transport_error_info error = {
		.error = EMSGSIZE,
		.path_mtu = 100,
	};
	bool registered = false, address_added = false;
	bool listener_released = false, probe_registered = false;
	int failed = 0;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	dev = netdev_alloc(sizeof(struct review_b6_capture), "b6mss0",
			   &review_b6_ops);
	check(dev != NULL, "allocate a TCP MSS test interface");
	if (!dev)
		goto done;
	capture = netdev_priv(dev);
	dev->type = ARPHRD_LOOPBACK;
	dev->flags |= NETDEV_F_LOOPBACK;
	registered = netdev_register(dev) == 0;
	check(registered, "register a TCP MSS test interface");
	if (!registered)
		goto done;
	check(netdev_set_mtu(dev, 1500) == 0 && netdev_set_up(dev, true) == 0,
	      "bring up the TCP MSS test interface");
	address_added =
		ipv4_address_add(dev, local, htonl(UINT32_C(0xffffff00)), 0) == 0;
	check(address_added, "assign the TCP MSS test address");
	if (!address_added)
		goto done;
	listener = tcp_endpoint_new(&listen_sock, AF_INET);
	check(listener != NULL, "allocate a TCP MSS listener");
	if (!listener)
		goto done;
	spinlock_init(&listen_sock.lock);
	listen_sock.private = listener;
	inet_address_set_ipv4(&listener->flow.local.address, local);
	listener->flow.local.port = local_port;
	listener->bind_address = listener->flow.local.address;
	listener->bound = true;
	listener->state = TCP_LISTEN;
	listener->backlog = 4;
	inet_address_set_ipv4(&flow.local.address, local);
	flow.local.port = local_port;
	inet_address_set_ipv4(&flow.remote.address, peer);
	flow.remote.port = htons(43100);
	check(!tcp_passive_open(listener, &flow, 1000, TCP_MAXWIN, 1, 0,
				false),
	      "queue a SYN that advertises a one-byte TCP MSS");
	child = tcp_lookup_exact(&flow, 0);
	check(child != NULL, "find the child of the one-byte MSS SYN");
	if (child)
		check(child->peer_mss >= TCP_RECEIVE_MSS_MIN,
		      "clamp the peer TCP MSS to the Linux minimum");
	check(!tcp_release(&listen_sock), "release the TCP MSS listener");
	listener_released = true;
	if (child) {
		tcp_endpoint_put(child);
		child = NULL;
	}

	probe = tcp_endpoint_new(NULL, AF_INET);
	check(probe != NULL, "allocate a TCP PMTU probe endpoint");
	if (!probe)
		goto done;
	inet_address_set_ipv4(&probe_flow.local.address, local);
	probe_flow.local.port = htons(42151);
	inet_address_set_ipv4(&probe_flow.remote.address, peer);
	probe_flow.remote.port = htons(43101);
	probe->flow = probe_flow;
	probe->state = TCP_SYN_SENT;
	probe->path_mss = TCP_MSS_DEFAULT;
	probe->local_mss = TCP_MSS_DEFAULT;
	probe->peer_mss = TCP_MSS_DEFAULT;
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&probe->lock);
	tcp_table_insert_locked(probe);
	spinlock_unlock(&probe->lock);
	spinlock_unlock(&tcp_table_lock);
	probe_registered = true;
	(void)inet_transport_error(IPPROTO_TCP, &probe_flow, &error);
	check(probe->path_mss >= TCP_RECEIVE_MSS_MIN,
	      "ignore an undersized IP PMTU report for TCP");

done:
	if (probe) {
		if (probe_registered)
			tcp_endpoint_abort(probe, 0);
		tcp_endpoint_put(probe);
	}
	if (child)
		tcp_endpoint_put(child);
	if (listener && !listener_released)
		(void)tcp_release(&listen_sock);
	if (address_added)
		(void)ipv4_address_delete(dev, local);
	if (registered)
		(void)netdev_unregister(dev);
	if (dev)
		netdev_put(dev);
	(void)capture;
#undef check
	return failed ? EIO : 0;
}

struct review_b6_fragment_churn {
	net_device *dev;
	uint32_t peer;
	unsigned int iterations;
};

static int review_b6_fragment_churn_worker(void *context)
{
	struct review_b6_fragment_churn *churn = context;
	uint8_t data[8] = { 0 };

	for (unsigned int index = 0; index < churn->iterations; index++) {
		struct iphdr header = {
			.version = IPVERSION,
			.ihl = sizeof(header) / 4U,
			.tot_len = htons(sizeof(header) + sizeof(data)),
			.id = htons((uint16_t)(0x7000U + index)),
			.frag_off = htons(IP_MF),
			.ttl = IPDEFTTL,
			.protocol = IPPROTO_UDP,
			.saddr = htonl(UINT32_C(0x0b000001) + index),
			.daddr = churn->peer,
		};
		uint8_t *output = NULL;
		size_t output_length = 0;
		int result = ipv4_fragment_reassemble(
			churn->dev, &header, &header, sizeof(header), data,
			sizeof(data), 0, true, &output, &output_length);

		free(output);
		if (result != EINPROGRESS && result != ENOBUFS)
			return result;
	}
	return 0;
}

static int review_b6_fragments(void)
{
	const uint32_t peer4 = htonl(UINT32_C(0xc6336902));
	const uint32_t local4 = htonl(UINT32_C(0xc6336901));
	uint8_t data[8] = { 0 };
	uint8_t prefix[sizeof(struct ipv6hdr) + sizeof(ipv6_fragment_header)] = { 0 };
	ipv6_fragment_header *fragment =
		(ipv6_fragment_header *)(prefix + sizeof(struct ipv6hdr));
	struct ipv6hdr *header6 = (struct ipv6hdr *)prefix;
	net_device *dev = NULL;
	uint8_t *output = NULL;
	size_t output_length = 0, boundary = 0;
	bool registered = false, address_added = false;
	int failed = 0, result;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	dev = netdev_alloc(sizeof(struct review_b6_capture), "b6f0",
			   &review_b6_ops);
	check(dev != NULL, "allocate an IP fragment test interface");
	if (!dev)
		goto done;
	dev->type = ARPHRD_ETHER;
	registered = netdev_register(dev) == 0;
	check(registered, "register an IP fragment test interface");
	if (!registered)
		goto done;
	check(netdev_set_up(dev, true) == 0,
	      "bring up the IP fragment test interface");
	address_added =
		ipv4_address_add(dev, local4, htonl(UINT32_C(0xffffff00)), 0) == 0;
	check(address_added, "assign the IP fragment test address");
	if (!address_added)
		goto done;
	for (unsigned int index = 0; index <= IPV4_FRAGMENT_QUEUE_MAX;
	     index++) {
		struct iphdr header = {
			.version = IPVERSION,
			.ihl = sizeof(header) / 4U,
			.tot_len = htons(sizeof(header) + sizeof(data)),
			.id = htons((uint16_t)(0x5000U + index)),
			.frag_off = htons(IP_MF),
			.ttl = IPDEFTTL,
			.protocol = IPPROTO_UDP,
			.saddr = htonl(ntohl(local4) + index + 1U),
			.daddr = peer4,
		};

		result = ipv4_fragment_reassemble(
			dev, &header, &header, sizeof(header), data,
			sizeof(data), 0, true, &output, &output_length);
		if (index < IPV4_FRAGMENT_QUEUE_MAX)
			check(result == EINPROGRESS,
			      "queue an IPv4 fragment for a unique source");
		else
			check(result == EINPROGRESS,
			      "evict an old IPv4 fragment queue at the limit");
		free(output);
		output = NULL;
	}
	check(ipv4_fragment_queue_count <= IPV4_FRAGMENT_QUEUE_MAX,
	      "bound the IPv4 fragment queue count");
	ipv4_fragment_expire(timer_read_milliseconds() +
			     IPV4_FRAGMENT_TIMEOUT_MS + 1U);
	{
		struct review_b6_fragment_churn churn = {
			.dev = dev,
			.peer = peer4,
			.iterations = 128,
		};
		task *worker = task_create_kernel_ex(
			"b6-frag-race", review_b6_fragment_churn_worker,
			&churn, TASK_PRIORITY_DEFAULT, false);
		int worker_result = 0;

		check(worker != NULL, "create an IP fragment race worker");
		if (worker && task_start(worker)) {
			check(false, "start an IP fragment race worker");
			task_free(worker);
			worker = NULL;
		} else if (worker) {
			for (unsigned int index = 0; index < 64; index++) {
				ipv4_fragment_expire(timer_read_milliseconds() +
						     IPV4_FRAGMENT_TIMEOUT_MS + 1U);
				ipv4_fragment_device_cleanup(dev);
				task_msleep(1);
			}
			if (task_join(worker, &worker_result))
				worker_result = EIO;
			check(!worker_result, "survive IP fragment eviction races");
		}
		ipv4_fragment_expire(timer_read_milliseconds() +
				     IPV4_FRAGMENT_TIMEOUT_MS + 1U);
		ipv4_fragment_device_cleanup(dev);
		check(!ipv4_fragment_queue_count && !ipv4_fragment_memory,
		      "release IP fragment accounting after eviction races");
	}

	header6->version = 6;
	header6->nexthdr = IPPROTO_FRAGMENT;
	fragment->next_header = IPPROTO_UDP;
	fragment->offset_flags = 0;
	for (unsigned int index = 0; index <= IPV6_FRAGMENT_QUEUE_MAX;
	     index++) {
		struct ipv6hdr candidate = *header6;
		ipv6_fragment_header candidate_fragment = *fragment;

		candidate.saddr.s6_addr[15] = (uint8_t)(index + 1U);
		candidate_fragment.identification =
			htonl(UINT32_C(0x60000000) + index);
		result = ipv6_fragment_reassemble(
			dev, prefix, &candidate, sizeof(candidate),
			sizeof(candidate),
			&candidate_fragment, data, sizeof(data), 0, true,
			&output, &output_length, &boundary);
		if (index < IPV6_FRAGMENT_QUEUE_MAX)
			check(result == EINPROGRESS,
			      "queue an IPv6 fragment for a unique source");
		else
			check(result == EINPROGRESS,
			      "evict an old IPv6 fragment queue at the limit");
		free(output);
		output = NULL;
	}
	check(ipv6_fragment_queue_count <= IPV6_FRAGMENT_QUEUE_MAX,
	      "bound the IPv6 fragment queue count");
	ipv6_fragment_expire(ipv6_now_ms() + IPV6_FRAGMENT_TIMEOUT_MS + 1U);

done:
	if (address_added)
		(void)ipv4_address_delete(dev, local4);
	if (registered)
		(void)netdev_unregister(dev);
	if (dev)
		netdev_put(dev);
#undef check
	return failed ? EIO : 0;
}

static int review_b6_scm_rights_users(void)
{
	file *sockfile = NULL;
	task *current = task_current();
	uid_t saved_euid;
	fd_table *saved_files = NULL, *test_files = NULL;
	size_t first_count = 0, second_count = 0, extra_count = 0;
	int failed = 0, fd = -1, result;
	bool euid_changed = false;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	if (!current)
		goto done;
	check(!socket_create_file(AF_INET, SOCK_DGRAM, 0, &sockfile),
	      "create an SCM_RIGHTS accounting socket");
	if (!sockfile)
		goto done;
	saved_files = current->files;
	test_files = fdtable_new();
	check(test_files != NULL, "allocate an SCM_RIGHTS descriptor table");
	if (!test_files)
		goto done;
	current->files = test_files;
	fd = fd_install(file_ref(sockfile), 0, 0);
	check(fd >= 0, "install the SCM_RIGHTS accounting descriptor");
	if (fd < 0)
		goto done;
	saved_euid = current->euid;
	current->euid = 1000;
	euid_changed = true;
	for (unsigned int index = 0; index < (unsigned int)fd_limit();
	     index++) {
		file *accounted = fd_get_inflight(fd);

		if (!accounted)
			break;
		result = unix_rights_account(accounted);
		if (result) {
			file_fd_unref(accounted);
			file_unref(accounted);
			break;
		}
		first_count++;
	}
	{
		file *accounted = fd_get_inflight(fd);

		if (accounted) {
			result = unix_rights_account(accounted);
			if (!result)
				extra_count++;
			else {
				file_fd_unref(accounted);
				file_unref(accounted);
			}
			check(result == ETOOMANYREFS,
			      "limit in-flight SCM_RIGHTS per user");
		}
	}
	current->euid = 1001;
	{
		file *accounted = fd_get_inflight(fd);

		if (accounted) {
			result = unix_rights_account(accounted);
			if (!result)
				second_count++;
			else {
				file_fd_unref(accounted);
				file_unref(accounted);
			}
			check(!result,
			      "keep SCM_RIGHTS capacity for another user");
		}
	}
	current->euid = 1000;
	for (size_t index = 0; index < first_count + extra_count; index++)
		unix_rights_drop(sockfile);
	current->euid = 1001;
	for (size_t index = 0; index < second_count; index++)
		unix_rights_drop(sockfile);

done:
	if (current && euid_changed)
		current->euid = saved_euid;
	if (fd >= 0)
		(void)fd_close(fd);
	if (sockfile)
		file_unref(sockfile);
	if (current && test_files) {
		current->files = saved_files;
		fdtable_unref(test_files);
	}
#undef check
	return failed ? EIO : 0;
}

static int review_b6_scm_rollback(void)
{
	file *sockfile = NULL, *packet_files[1] = { 0 };
	struct unix_packet *packet = NULL;
	struct unix_endpoint receiver = { 0 };
	task *current = task_current();
	fd_table *saved_files = NULL, *test_files = NULL;
	socket_message message = { 0 };
	bool table_installed = false;
	int failed = 0, result, reserved = -1;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	if (!current)
		goto done;
	check(!socket_create_file(AF_INET, SOCK_DGRAM, 0, &sockfile),
	      "create an SCM_RIGHTS rollback socket");
	if (!sockfile)
		goto done;
	saved_files = current->files;
	test_files = fdtable_new();
	check(test_files != NULL, "allocate an SCM_RIGHTS rollback table");
	if (!test_files)
		goto done;
	current->files = test_files;
	table_installed = true;
	packet = zalloc(sizeof(*packet));
	check(packet != NULL, "allocate an SCM_RIGHTS rollback packet");
	if (!packet)
		goto done;
	packet_files[0] = sockfile;
	packet->files = packet_files;
	packet->file_count = 1;
	message.control.address = (uintn_t)(UINTPTR_MAX - 4U);
	message.control.length = 128;
	message.control_length = CMSG_SPACE(sizeof(int));
	result = unix_control_emit(&receiver, &message, packet);
	check(result == EFAULT,
	      "leave SCM_RIGHTS unpublished when control output fails");
	check(fd_count() == 0,
	      "publish no SCM_RIGHTS descriptors on control failure");
	reserved = fd_reserve(0);
	check(reserved == 0, "clear reserved SCM_RIGHTS slots on rollback");
	if (reserved >= 0)
		fd_unreserve(reserved);

done:
	if (packet)
		free(packet);
	if (sockfile)
		file_unref(sockfile);
	if (current && table_installed) {
		current->files = saved_files;
		fdtable_unref(test_files);
	}
#undef check
	return failed ? EIO : 0;
}

#define REVIEW_B6_OOO_LIMIT 64U

static tcp_rx_chunk *review_b6_tcp_chunk(size_t length)
{
	tcp_rx_chunk *chunk;

	chunk = malloc(sizeof(*chunk) + length);
	if (!chunk)
		return NULL;
	memzero(chunk, sizeof(*chunk));
	chunk->charge = sizeof(*chunk) + length;
	chunk->length = length;
	return chunk;
}

static int review_b6_tcp_out_of_order(void)
{
	tcp_endpoint *endpoint = NULL;
	size_t accepted = 0;
	int failed = 0;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	endpoint = tcp_endpoint_new(NULL, AF_INET);
	check(endpoint != NULL, "allocate a TCP out-of-order test endpoint");
	if (!endpoint)
		goto done;
	spinlock_lock(&endpoint->lock);
	endpoint->state = TCP_ESTABLISHED;
	endpoint->rcv_nxt = 1000;
	for (unsigned int index = 0; index <= REVIEW_B6_OOO_LIMIT; index++) {
		tcp_rx_chunk *chunk = review_b6_tcp_chunk(8);
		size_t queued = 0;

		if (!chunk) {
			check(false, "allocate a TCP out-of-order test chunk");
			break;
		}
		queued = tcp_rx_queue_out_of_order_locked(
			endpoint, chunk, 1008 + index * 8U, 8, NULL);
		if (queued)
			accepted++;
		else
			tcp_rx_free(chunk);
	}
	spinlock_unlock(&endpoint->lock);
	check(accepted == REVIEW_B6_OOO_LIMIT,
	      "bound the TCP out-of-order chunk queue");

done:
	if (endpoint)
		tcp_endpoint_put(endpoint);
#undef check
	return failed ? EIO : 0;
}

static int review_b6_tcp_icmp_sequence(void)
{
	const uint32_t local = htonl(UINT32_C(0xc6336a01));
	const uint32_t peer = htonl(UINT32_C(0xc6336a02));
	const uint32_t initial = UINT32_C(0x12345678);
	struct tcphdr header = {
		.source = htons(42160),
		.dest = htons(42161),
		.doff = sizeof(header) / 4U,
	};
	inet_flow flow = { 0 };
	inet_transport_error_info error = {
		.error = ECONNREFUSED,
		.payload = &header,
		.length = sizeof(header),
	};
	tcp_endpoint *probe = NULL;
	bool registered = false;
	int failed = 0;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	probe = tcp_endpoint_new(NULL, AF_INET);
	check(probe != NULL, "allocate a TCP ICMP sequence test endpoint");
	if (!probe)
		goto done;
	inet_address_set_ipv4(&flow.local.address, local);
	flow.local.port = header.source;
	inet_address_set_ipv4(&flow.remote.address, peer);
	flow.remote.port = header.dest;
	probe->flow = flow;
	probe->state = TCP_SYN_SENT;
	probe->iss = initial;
	probe->snd_una = initial;
	probe->snd_nxt = initial;
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&probe->lock);
	tcp_table_insert_locked(probe);
	spinlock_unlock(&probe->lock);
	spinlock_unlock(&tcp_table_lock);
	registered = true;
	header.seq = htonl(initial + 1000U);
	(void)inet_transport_error(IPPROTO_TCP, &flow, &error);
	check(!probe->error,
	      "ignore a TCP ICMP error with the wrong SYN sequence");
	spinlock_lock(&probe->lock);
	probe->error = 0;
	spinlock_unlock(&probe->lock);
	header.seq = htonl(initial);
	(void)inet_transport_error(IPPROTO_TCP, &flow, &error);
	check(probe->error == ECONNREFUSED,
	      "accept a TCP ICMP error with the SYN sequence");

done:
	if (probe) {
		if (registered)
			tcp_endpoint_abort(probe, 0);
		tcp_endpoint_put(probe);
	}
#undef check
	return failed ? EIO : 0;
}

#define REVIEW_B6_MULTICAST_LIMIT 20U

static int review_b6_udp_multicast_limit(void)
{
	net_device *loopback = NULL;
	file *socket_file = NULL;
	int failed = 0, result = 0;

#define check(condition, message) \
	NETWORK_SELFTEST_CHECK(failed, condition, message)

	loopback = netdev_get_by_name("lo");
	check(loopback != NULL, "find loopback for UDP multicast membership");
	if (!loopback)
		goto done;
	check(!socket_create_file(AF_INET, SOCK_DGRAM, 0, &socket_file),
	      "create a UDP multicast membership socket");
	if (!socket_file)
		goto done;
	for (unsigned int index = 0; index < REVIEW_B6_MULTICAST_LIMIT;
	     index++) {
		struct ip_mreqn request = {
			.imr_multiaddr.s_addr =
				htonl(UINT32_C(0xef010001) + index),
			.imr_ifindex = (int)loopback->ifindex,
		};
		socket_buffer option = {
			.address = (uintn_t)&request,
			.length = sizeof(request),
		};

		result = socket_setsockopt(socket_from_file(socket_file),
					   IPPROTO_IP, IP_ADD_MEMBERSHIP,
					   &option);
		if (result) {
			check(false, "add a UDP multicast membership");
			break;
		}
	}
	{
		struct ip_mreqn request = {
			.imr_multiaddr.s_addr = htonl(UINT32_C(0xef010015)),
			.imr_ifindex = (int)loopback->ifindex,
		};
		socket_buffer option = {
			.address = (uintn_t)&request,
			.length = sizeof(request),
		};

		result = socket_setsockopt(socket_from_file(socket_file),
					   IPPROTO_IP, IP_ADD_MEMBERSHIP,
					   &option);
		check(result == ENOBUFS,
		      "limit UDP multicast memberships per socket");
	}

done:
	if (socket_file)
		file_unref(socket_file);
	if (loopback)
		netdev_put(loopback);
#undef check
	return failed ? EIO : 0;
}

int network_selftest_review_b6(void)
{
	int failed = 0;

	if (review_b6_ipv4_martian())
		failed++;
	if (review_b6_tcp_linger())
		failed++;
	if (review_b6_random_ports())
		failed++;
	if (review_b6_tcp_isn())
		failed++;
	if (review_b6_ipv4_identification())
		failed++;
	if (review_b6_tcp_syn_flood())
		failed++;
	if (review_b6_tcp_open_reference())
		failed++;
	if (review_b6_tcp_mss())
		failed++;
	if (review_b6_fragments())
		failed++;
	if (review_b6_scm_rights_users())
		failed++;
	if (review_b6_scm_rollback())
		failed++;
	if (review_b6_tcp_out_of_order())
		failed++;
	if (review_b6_tcp_icmp_sequence())
		failed++;
	if (review_b6_udp_multicast_limit())
		failed++;
	return failed ? EIO : 0;
}
