/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "network-selftest"
#include<errno.h>
#include<netinet/in.h>
#include<netinet/udp.h>
#include<sys/socket.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/net/udp.h>
#include"network-selftest-private.h"
#include"../../../network/udp/udp-private.h"

#ifdef CONFIG_FULL_SELFTEST
static int udp_autoport_test(void){
	int failed=0,one=1;
	socket_buffer option={.address=(uintn_t)&one,.length=sizeof(one)};
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	for(int family=AF_INET;family<=AF_INET6;family+=AF_INET6-AF_INET)
		for(int reuse=1;reuse<=3;reuse++)
		for(int different=0;different<2;different++)
		for(int exhausted=0;exhausted<2;exhausted++)
		for(int mode=0;mode<3;mode++){
			file*old=NULL,*fresh=NULL;
			socket_address address={0};
			struct sockaddr_in ipv4={.sin_family=AF_INET};
			struct sockaddr_in6 ipv6={.sin6_family=AF_INET6};
			address.length=family==AF_INET?sizeof(ipv4):sizeof(ipv6);
			memcpy(address.data,family==AF_INET?(void*)&ipv4:(void*)&ipv6,address.length);
			check(!socket_create_file(family,SOCK_DGRAM,IPPROTO_UDP,&old)&&
				!socket_create_file(family,SOCK_DGRAM,IPPROTO_UDP,&fresh),"create UDP automatic-port fixture");
			if(!old||!fresh)goto next;
			for(int bit=1;bit<=2;bit++)if(reuse&bit){
				int name=bit==1?SO_REUSEADDR:SO_REUSEPORT;
				check(!socket_setsockopt(socket_from_file(old),SOL_SOCKET,name,&option)&&
					!socket_setsockopt(socket_from_file(fresh),SOL_SOCKET,name,&option),"set UDP automatic-port reuse options");
			}
			if(socket_bind(socket_from_file(old),&address)){check(false,"reserve UDP candidate");goto next;}
			udp_endpoint*occupied=socket_from_file(old)->private,*candidate=socket_from_file(fresh)->private;
			socket_from_file(old)->creator_uid=1003;
			socket_from_file(fresh)->creator_uid=different?1004:1003;
			candidate->test_ephemeral_first=ntohs(occupied->flow.local.port);
			candidate->test_ephemeral_attempts=exhausted?1:0;
			int result;
			if(mode==0)result=socket_bind(socket_from_file(fresh),&address);
			else{
				if(family==AF_INET){ipv4.sin_addr.s_addr=htonl(INADDR_LOOPBACK);ipv4.sin_port=htons(9);}
				else{ipv6.sin6_addr.s6_addr[15]=1;ipv6.sin6_port=htons(9);}
				memcpy(address.data,family==AF_INET?(void*)&ipv4:(void*)&ipv6,address.length);
				if(mode==1)result=socket_connect(socket_from_file(fresh),&address,0);
				else{
					char byte='x';
					size_t sent=0;
					socket_iovec iov={.base=(uintn_t)&byte,.length=1};
					socket_message msg={.iov=&iov,.iov_count=1,.length=1,.has_name=true,.name=address};
					result=socket_sendmsg(socket_from_file(fresh),&msg,&sent);
				}
			}
			/* Autoport never shares, deliberately stricter than Linux UDP REUSEADDR. */
			check(exhausted?result==EADDRINUSE&&!candidate->bound:
				!result&&candidate->flow.local.port&&candidate->flow.local.port!=occupied->flow.local.port,
				"automatic UDP bind, connect and send skip a reusable occupied candidate");
			next:
			file_unref(fresh);file_unref(old);
		}
	#undef check
	return failed?EIO:0;
}

static int udp_released_fanout_test(void)
{
	int failed = 0, one = 1;
	file *live = NULL, *released = NULL;
	udp_endpoint *retired = NULL;
	net_device *loop = NULL;
	struct sockaddr_in local = {
		.sin_family = AF_INET,
		.sin_addr = { .s_addr = htonl(INADDR_ANY) },
		.sin_port = htons(40126),
	};
	socket_address address = { .length = sizeof(local) };
	socket_buffer option = {
		.address = (uintn_t)&one,
		.length = sizeof(one),
	};
	struct ip_mreq membership = {
		.imr_multiaddr = { .s_addr = htonl(0xef010126U) },
		.imr_interface = { .s_addr = htonl(INADDR_LOOPBACK) },
	};
	#define check(condition, message) NETWORK_SELFTEST_CHECK(failed, condition, message)
	memcpy(address.data, &local, sizeof(local));
	loop = netdev_get_by_name("lo");
	check(
		socket_create_file(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0, &live) == 0 &&
		socket_create_file(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0, &released) == 0,
		"create UDP release fanout fixtures"
	);
	if (!loop || !live || !released)
		goto out;
	check(
		socket_setsockopt(socket_from_file(live), SOL_SOCKET, SO_REUSEADDR, &option) == 0 &&
		socket_setsockopt(
			socket_from_file(released), SOL_SOCKET, SO_REUSEADDR, &option
		) == 0 &&
		socket_bind(socket_from_file(live), &address) == 0 &&
		socket_bind(socket_from_file(released), &address) == 0,
		"bind UDP fanout fixtures before release"
	);
	check(
		socket_setsockopt(socket_from_file(live), SOL_IP, IP_ADD_MEMBERSHIP,
			&(socket_buffer){
				.address = (uintn_t)&membership,
				.length = sizeof(membership),
			}) == 0 &&
		socket_setsockopt(socket_from_file(released), SOL_IP, IP_ADD_MEMBERSHIP,
			&(socket_buffer){
				.address = (uintn_t)&membership,
				.length = sizeof(membership),
			}) == 0,
		"join the UDP multicast fanout group"
	);
	retired = udp_endpoint_get(socket_from_file(released)->private);
	check(retired != NULL, "retain the released UDP endpoint for fanout checks");
	file_unref(released);
	released = NULL;
	if (!retired)
		goto out;
	{
		struct udphdr header = {
			.source = htons(41000),
			.dest = htons(40126),
			.len = htons(sizeof(header)),
		};
		inet_packet_info info = {
			.dev = loop,
			.ifindex = loop->ifindex,
			.hop_limit = 64,
		};
		inet_address_set_ipv4(&info.source, htonl(0x7f000002U));
		inet_address_set_ipv4(&info.destination, htonl(0x7f000001U));
		inet_address_set_ipv4(&info.local_address, htonl(0x7f000001U));
		check(
			udp_receive(&info, &header, sizeof(header)) == 0,
			"discard unicast traffic after udp_release"
		);
		info.broadcast = true;
		inet_address_set_ipv4(&info.destination, htonl(INADDR_BROADCAST));
		check(
			udp_receive(&info, &header, sizeof(header)) == 0,
			"discard broadcast traffic after udp_release"
		);
		info.broadcast = false;
		info.multicast = true;
		inet_address_set_ipv4(&info.destination, htonl(0xef010126U));
		check(
			udp_receive(&info, &header, sizeof(header)) == 0,
			"discard multicast traffic after udp_release"
		);
	}
	spinlock_lock(&retired->lock);
	check(
		retired->owner == NULL && !retired->bound && retired->queued_records == 0,
		"udp_release detaches the endpoint before all fanout modes"
	);
	spinlock_unlock(&retired->lock);
out:
	if (released)
		file_unref(released);
	if (live)
		file_unref(live);
	if (retired)
		udp_endpoint_put(retired);
	if (loop)
		netdev_put(loop);
	#undef check
	return failed ? EIO : 0;
}
#endif

int network_selftest_udp_options(void)
{
	struct sockaddr_in multicast = {
		.sin_family = AF_INET,
		.sin_port = htons(42123),
		.sin_addr = { .s_addr = htonl(INADDR_LOOPBACK) },
	};
	socket_address multicast_address = { .length = sizeof(multicast) };
	task *current = task_current();
	uid_t saved_euid = current ? current->euid : 0;
	socket_buffer option;
	socket *first, *second;
	socklen_t length;
	file *reuse_a = NULL, *reuse_b = NULL;
	file *reuse_port_a = NULL, *reuse_port_b = NULL;
	file *combined_a = NULL, *combined_b = NULL;
	file *fanout_a = NULL, *fanout_b = NULL;
	int value=0,failed=0,one=1;
#ifdef CONFIG_FULL_SELFTEST
	if(udp_autoport_test())failed++;
	if (udp_released_fanout_test())
		failed++;
#endif
	file *ipv6 = NULL, *ipv4 = NULL;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	memcpy(multicast_address.data, &multicast, sizeof(multicast));
	check(
		socket_create_file(AF_INET, SOCK_DGRAM, 0, &reuse_a) == 0 &&
		      socket_create_file(AF_INET, SOCK_DGRAM, 0, &reuse_b) == 0,
		"create UDP SO_REUSEADDR multicast sockets"
	);
	if (reuse_a && reuse_b) {
		option = (socket_buffer) {
			.address = (uintn_t)&one,
			.length = sizeof(one),
		};
		first = socket_from_file(reuse_a);
		second = socket_from_file(reuse_b);
		first->creator_uid = current ? saved_euid : 0;
		second->creator_uid = current ? saved_euid : 0;
		check(!socket_setsockopt(first, SOL_SOCKET, SO_REUSEADDR,
					 &option) &&
		      !socket_setsockopt(second, SOL_SOCKET, SO_REUSEADDR,
					 &option),
			"enable UDP address reuse independently");
		check(!socket_bind(first, &multicast_address),
			"bind the first UDP multicast socket");
		if (current)
			current->euid = 1000;
		second->creator_uid = current ? current->euid : 1000;
		check(!socket_bind(second, &multicast_address),
			"allow a cross-UID UDP multicast SO_REUSEADDR bind");
		if (current)
			current->euid = saved_euid;
		second->creator_uid = current ? saved_euid : 0;
	}
	check(
		socket_create_file(AF_INET, SOCK_DGRAM, 0, &reuse_port_a) == 0 &&
		      socket_create_file(AF_INET, SOCK_DGRAM, 0, &reuse_port_b) == 0,
		"create UDP SO_REUSEPORT multicast sockets"
	);
	if (reuse_port_a && reuse_port_b) {
		multicast.sin_port = htons(42124);
		memcpy(multicast_address.data, &multicast, sizeof(multicast));
		option = (socket_buffer) {
			.address = (uintn_t)&one,
			.length = sizeof(one),
		};
		first = socket_from_file(reuse_port_a);
		second = socket_from_file(reuse_port_b);
		first->creator_uid = current ? saved_euid : 0;
		second->creator_uid = current ? saved_euid : 0;
		check(!socket_setsockopt(first, SOL_SOCKET, SO_REUSEPORT,
					 &option) &&
		      !socket_setsockopt(second, SOL_SOCKET, SO_REUSEPORT,
					 &option),
			"enable UDP port reuse independently");
		check(!socket_bind(first, &multicast_address),
			"bind the first UDP SO_REUSEPORT multicast socket");
		if (current)
			current->euid = 1000;
		second->creator_uid = current ? current->euid : 1000;
		check(socket_bind(second, &multicast_address) == EADDRINUSE,
			"keep cross-UID UDP SO_REUSEPORT separation");
		if (current)
			current->euid = saved_euid;
		second->creator_uid = current ? saved_euid : 0;
	}
	check(
		socket_create_file(AF_INET, SOCK_DGRAM, 0, &combined_a) == 0 &&
		      socket_create_file(AF_INET, SOCK_DGRAM, 0, &combined_b) == 0,
		"create UDP combined reuse sockets"
	);
	if (combined_a && combined_b) {
		multicast.sin_port = htons(42125);
		memcpy(multicast_address.data, &multicast, sizeof(multicast));
		option = (socket_buffer) {
			.address = (uintn_t)&one,
			.length = sizeof(one),
		};
		first = socket_from_file(combined_a);
		second = socket_from_file(combined_b);
		first->creator_uid = current ? saved_euid : 0;
		second->creator_uid = current ? saved_euid : 0;
		check(!socket_setsockopt(first, SOL_SOCKET, SO_REUSEADDR,
					 &option) &&
		      !socket_setsockopt(first, SOL_SOCKET, SO_REUSEPORT,
					 &option) &&
		      !socket_setsockopt(second, SOL_SOCKET, SO_REUSEADDR,
					 &option) &&
		      !socket_setsockopt(second, SOL_SOCKET, SO_REUSEPORT,
					 &option),
			"enable combined UDP address and port reuse independently");
		check(!socket_bind(first, &multicast_address),
			"bind the first combined reuse socket");
		if (current)
			current->euid = 1000;
		second->creator_uid = current ? current->euid : 1000;
		check(
			!socket_bind(second, &multicast_address),
			"allow a cross-UID combined UDP reuse bind"
		);
		if (current)
			current->euid = saved_euid;
		file_unref(combined_b);
		combined_b = NULL;
		check(
			socket_create_file(AF_INET, SOCK_DGRAM, 0, &combined_b) == 0,
			"create a fresh same-UID combined reuse socket"
		);
		if (combined_b)
			second = socket_from_file(combined_b);
		if (combined_b)
			second->creator_uid = current ? saved_euid : 0;
		check(
			combined_b &&
			!socket_setsockopt(second, SOL_SOCKET, SO_REUSEADDR, &option) &&
			!socket_setsockopt(second, SOL_SOCKET, SO_REUSEPORT, &option) &&
			!socket_bind(second, &multicast_address),
			"allow a same-UID combined UDP reuse bind"
		);
	}
	check(
		socket_create_file(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0,
				   &fanout_a) == 0 &&
		      socket_create_file(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0,
					 &fanout_b) == 0,
		"create UDP UID fanout sockets"
	);
	if (fanout_a && fanout_b) {
		struct sockaddr_in shared = {
			.sin_family = AF_INET,
			.sin_port = htons(42126),
			.sin_addr = { .s_addr = htonl(INADDR_LOOPBACK) },
		};
		socket_address shared_address = { .length = sizeof(shared) };
		inet_packet_info info = { 0 };
		size_t got_a = 0, got_b = 0;

		memcpy(shared_address.data, &shared, sizeof(shared));
		first = socket_from_file(fanout_a);
		second = socket_from_file(fanout_b);
		first->creator_uid = current ? current->euid : 0;
		second->creator_uid = first->creator_uid;
		option = (socket_buffer) {
			.address = (uintn_t)&one,
			.length = sizeof(one),
		};
		check(!socket_setsockopt(first, SOL_SOCKET, SO_REUSEADDR,
					 &option) &&
		      !socket_setsockopt(second, SOL_SOCKET, SO_REUSEADDR,
					 &option) &&
		      !socket_bind(first, &shared_address) &&
		      !socket_bind(second, &shared_address),
			"bind two cross-UID UDP address reuse sockets");
		check(!socket_setsockopt(first, SOL_SOCKET, SO_REUSEPORT,
					 &option),
			"enable UDP port reuse on the first UID");
		if (current)
			current->euid = 1000;
		second->creator_uid = current ? current->euid : 1000;
		check(socket_setsockopt(second, SOL_SOCKET, SO_REUSEPORT,
					&option) == EADDRINUSE,
			"reject enabling port reuse on a cross-UID bound socket");
		if (current)
			current->euid = saved_euid;
		second->creator_uid = first->creator_uid;
		check(!socket_setsockopt(second, SOL_SOCKET, SO_REUSEPORT,
					 &option),
			"allow enabling port reuse within the same UID");
		inet_address_set_ipv4(&info.source, htonl(UINT32_C(0x7f000002)));
		inet_address_set_ipv4(&info.destination, htonl(INADDR_LOOPBACK));
		inet_address_set_ipv4(&info.local_address, htonl(INADDR_LOOPBACK));
		for (unsigned i = 0; i < 32; i++) {
			struct udphdr header = {
				.source = htons((uint16_t)(30000 + i)),
				.dest = shared.sin_port,
				.len = htons(sizeof(header)),
			};
			uint8_t data[8] = { 0 };
			socket_iovec iov = {
				.base = (uintn_t)data,
				.length = sizeof(data),
			};
			socket_message message = {
				.iov = &iov,
				.iov_count = 1,
				.length = sizeof(data),
				.flags = MSG_DONTWAIT,
			};
			size_t received = 0;

			check(udp_receive(&info, &header, sizeof(header)) == 0,
			      "receive a same-UID UDP port reuse flow");
			if (!socket_recvmsg(first, &message, &received))
				got_a++;
			received = 0;
			if (!socket_recvmsg(second, &message, &received))
				got_b++;
		}
		check(got_a + got_b == 32,
		      "deliver same-UID UDP port reuse unicast packets");
		got_a = 0;
		got_b = 0;
		second->creator_uid = 1000;
		for (unsigned i = 0; i < 128; i++) {
			struct udphdr header = {
				.source = htons((uint16_t)(20000 + i)),
				.dest = shared.sin_port,
				.len = htons(sizeof(header)),
			};
			uint8_t data[8] = { 0 };
			socket_iovec iov = {
				.base = (uintn_t)data,
				.length = sizeof(data),
			};
			socket_message message = {
				.iov = &iov,
				.iov_count = 1,
				.length = sizeof(data),
				.flags = MSG_DONTWAIT,
			};
			size_t received = 0;

			check(udp_receive(&info, &header, sizeof(header)) == 0,
			      "receive a UDP flow in the UID fanout test");
			if (!socket_recvmsg(first, &message, &received))
				got_a++;
			received = 0;
			if (!socket_recvmsg(second, &message, &received))
				got_b++;
		}
		check(got_a + got_b == 128 && (got_a == 0 || got_b == 0),
		      "keep unicast UDP port reuse within one UID group");
	}
	check(
		socket_create_file(AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,0,&ipv6)==0,
		"create an IPv6 UDP socket for checksum options"
	);
	if(ipv6){
		struct sockaddr_in6 local={
			.sin6_family=AF_INET6,
			.sin6_port=htons(42000),
		};
		socket_address local_address={.length=sizeof(local)};
		option=(socket_buffer){
			.address=(uintn_t)&value,
			.length=sizeof(value),
		};
		value=1;
		check(
			socket_setsockopt(
				socket_from_file(ipv6),SOL_UDP,UDP_NO_CHECK6_TX,&option
			)==0,
			"enable IPv6 UDP zero-checksum transmission"
		);
		value=0;
		length=sizeof(value);
		check(
			socket_getsockopt(
				socket_from_file(ipv6),SOL_UDP,UDP_NO_CHECK6_TX,&option,&length
			)==0&&value==1&&length==sizeof(value),
			"read IPv6 UDP zero-checksum transmission state"
		);
		value=1;
		check(
			socket_setsockopt(
				socket_from_file(ipv6),SOL_UDP,UDP_NO_CHECK6_RX,&option
			)==0,
			"enable IPv6 UDP zero-checksum reception"
		);
		value=0;
		length=sizeof(value);
		check(
			socket_getsockopt(
				socket_from_file(ipv6),SOL_UDP,UDP_NO_CHECK6_RX,&option,&length
			)==0&&value==1&&length==sizeof(value),
			"read IPv6 UDP zero-checksum reception state"
		);
		local.sin6_addr.s6_addr[15]=1;
		memcpy(local_address.data,&local,sizeof(local));
		check(
			socket_bind(socket_from_file(ipv6),&local_address)==0,
			"bind an IPv6 UDP socket for zero-checksum receive"
		);
		{
			struct udphdr header={
				.source=htons(42001),
				.dest=htons(42000),
				.len=htons(sizeof(header)),
			};
			inet_packet_info info={0};
			uint8_t byte=0;
			socket_iovec iov={.base=(uintn_t)&byte,.length=sizeof(byte)};
			socket_message message={
				.iov=&iov,
				.iov_count=1,
				.length=sizeof(byte),
				.flags=MSG_DONTWAIT,
			};
			size_t received=0;
			inet_address_set_ipv6(&info.source,local.sin6_addr.s6_addr);
			inet_address_set_ipv6(&info.destination,local.sin6_addr.s6_addr);
			check(
				udp_receive(&info,&header,sizeof(header))==0&&
				socket_recvmsg(socket_from_file(ipv6),&message,&received)==0&&
				received==0,
				"receive an IPv6 UDP datagram without a checksum when enabled"
			);
		}
		file_unref(ipv6);
	}
	check(
		socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&ipv4)==0,
		"create an IPv4 UDP socket for checksum option rejection"
	);
	if(ipv4){
		option=(socket_buffer){
			.address=(uintn_t)&value,
			.length=sizeof(value),
		};
		check(
			socket_setsockopt(
				socket_from_file(ipv4),SOL_UDP,UDP_NO_CHECK6_TX,&option
			)==ENOPROTOOPT,
			"reject IPv6 UDP checksum options on IPv4 sockets"
		);
		check(
			socket_setsockopt(
				socket_from_file(ipv4),SOL_UDP,UDP_NO_CHECK6_RX,&option
			)==ENOPROTOOPT,
			"reject IPv6 UDP checksum reception options on IPv4 sockets"
		);
		file_unref(ipv4);
	}
	#undef check
	file_unref(fanout_b);
	file_unref(fanout_a);
	file_unref(combined_b);
	file_unref(combined_a);
	file_unref(reuse_port_b);
	file_unref(reuse_port_a);
	file_unref(reuse_b);
	file_unref(reuse_a);
	return failed?EIO:0;
}
