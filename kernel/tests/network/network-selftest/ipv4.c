/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * IPv4 fragmentation and reassembly regression tests.
 */

#define TAG "network-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<sys/socket.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/ip_icmp.h>
#include<netinet/udp.h>
#include<linux/if_ether.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include"network-selftest-private.h"

#define IPV4_TEST_MTU 68U
#define IPV4_TEST_PACKET_MAX 256U

typedef struct ipv4_test_state{
	uint8_t packet[IPV4_TEST_PACKET_MAX];
	size_t packet_length;
	uint16_t identification;
	unsigned fragments;
	bool saw_last;
	bool invalid;
	uint32_t source;
}ipv4_test_state;

static int ipv4_test_xmit(net_device*dev,const void*packet,size_t length){
	ipv4_test_state*state=netdev_priv(dev);
	struct iphdr header;
	size_t header_length,payload_length,offset;
	uint16_t fragments;
	bool more;
	if(unlikely(!state||!packet||length<sizeof(header))){
		if(state)state->invalid=true;
		return 0;
	}
	memcpy(&header,packet,sizeof(header));
	state->source = header.saddr;
	header_length=(size_t)header.ihl*4U;
	fragments=ntohs(header.frag_off);
	offset=(size_t)(fragments&IP_OFFMASK)*8U;
	more=has_bit(fragments,IP_MF);
	if(
		header.version!=IPVERSION||header_length<sizeof(header)||
		header_length>length||ntohs(header.tot_len)!=length||
		internet_checksum(packet,header_length)!=0||length>IPV4_TEST_MTU||
		header.protocol!=IPPROTO_UDP||has_bit(fragments,IP_DF)
	)state->invalid=true;
	payload_length=length>=header_length?length-header_length:0;
	if(
		offset!=state->packet_length||
		payload_length>sizeof(state->packet)-state->packet_length||
		(more&&(payload_length&7U))||state->saw_last
	)state->invalid=true;
	if(!state->fragments)state->identification=header.id;
	else if(state->identification!=header.id)state->invalid=true;
	if(!state->invalid){
		memcpy(state->packet+offset,(const uint8_t*)packet+header_length,payload_length);
		state->packet_length+=payload_length;
	}
	state->fragments++;
	if(!more)state->saw_last=true;
	return 0;
}

static const net_device_ops ipv4_test_ops={
	.start_xmit=ipv4_test_xmit,
};

static bool default_ipv4_is(net_device*dev){
	uint32_t source,hop;
	net_device*selected;
	if(ipv4_route_resolve(htonl(0xcb0071feU),0,&selected,&source,&hop))
		return false;
	bool match=selected==dev;
	netdev_put(selected);
	return match;
}

static bool default_ipv6_is(net_device*dev){
	struct in6_addr destination={.s6_addr={0x20,0x01,0x0d,0xb8,0xff}};
	struct in6_addr source,hop;
	net_device*selected;
	if(ipv6_route_resolve(&destination,0,&selected,&source,&hop))return false;
	bool match=selected==dev;
	netdev_put(selected);
	return match;
}

static int default_route_failover(void){
	net_device*links[3]={0};
	const unsigned metrics[]={10,10,20};
	const unsigned priorities[]={5,9,15};
	const uint32_t target=htonl(0xcb0071feU);
	const struct in6_addr target6={.s6_addr={0x20,0x01,0x0d,0xb8,0xff}};
	const struct in6_addr local_peer={.s6_addr={0x20,0x01,0x0d,0xb8,0,1,
		0,0,0,0,0,0,0,0,0,0xfe}};
	const struct in6_addr preferred_source={.s6_addr={0x20,0x01,0x0d,0xb8,0,2,
		0,0,0,0,0,0,0,0,0,1}};
	ipv4_route_info selected4;
	ipv6_route_info selected6;
	int failed=0;
	for(size_t i=0;i<ARRAY_SIZE(links);i++){
		uint32_t address=htonl(0xc0000201U+(i<<8));
		struct in6_addr local={.s6_addr={0x20,0x01,0x0d,0xb8}};
		local.s6_addr[5]=i+1;
		local.s6_addr[15]=1;
		links[i]=netdev_alloc(sizeof(ipv4_test_state),"ndef%d",&ipv4_test_ops);
		if(!links[i])goto setup_failed;
		links[i]->type=ARPHRD_ETHER;
		links[i]->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST|NETDEV_F_NOARP;
		links[i]->addr_len=6;
		links[i]->dev_addr[0]=2;
		links[i]->dev_addr[5]=i+1;
		if(netdev_register(links[i])||netdev_set_up(links[i],true)||
		   netdev_set_carrier(links[i],true))goto setup_failed;
		if(ipv4_address_add(links[i],address,htonl(0xffffff00U),0)||
		   ipv6_address_add(links[i],&local,64,IPV6_ADDRESS_F_PERMANENT))
			goto setup_failed;
		ipv4_route_info v4={.ifindex=links[i]->ifindex,.metric=metrics[i],
			.priority=priorities[i],.flags=RTF_UP};
		ipv6_route_info v6={.ifindex=links[i]->ifindex,.metric=metrics[i],
			.priority=priorities[i],.flags=RTF_UP};
		if(ipv4_route_add_owned(&v4,1)||
		   ipv6_route_add_owned(&v6,1,UINT64_MAX))goto setup_failed;
	}
	NETWORK_SELFTEST_CHECK(failed,default_ipv4_is(links[1])&&
		default_ipv6_is(links[1]),"both families prefer the lower default metric, then higher priority");
	NETWORK_SELFTEST_CHECK(failed,!ipv4_route_query(target,0,&selected4)&&
		!ipv6_route_query(&target6,0,&selected6)&&
		selected4.ifindex==links[1]->ifindex&&selected6.ifindex==links[1]->ifindex&&
		selected4.priority==9&&selected6.priority==9,
		"route queries return the forwarding decision in both families");
	NETWORK_SELFTEST_CHECK(failed,!ipv4_route_query(htonl(0xc00002feU),0,&selected4)&&
		!ipv6_route_query(&local_peer,0,&selected6)&&
		selected4.ifindex==links[0]->ifindex&&selected6.ifindex==links[0]->ifindex,
		"more specific routes still take precedence over a preferred default");
	NETWORK_SELFTEST_CHECK(failed,!netdev_set_carrier(links[1],false)&&
		default_ipv4_is(links[0])&&default_ipv6_is(links[0]),
		"both families bypass a default route without carrier");
	NETWORK_SELFTEST_CHECK(failed,ipv4_route_query(target,links[1]->ifindex,&selected4)==ENETUNREACH&&
		ipv6_route_query(&target6,links[1]->ifindex,&selected6)==ENETUNREACH,
		"bound route queries do not use another link as fallback");
	NETWORK_SELFTEST_CHECK(failed,!netdev_set_up(links[0],false)&&
		default_ipv4_is(links[2])&&default_ipv6_is(links[2]),
		"both families bypass an administratively down default route");
	NETWORK_SELFTEST_CHECK(failed,!netdev_set_carrier(links[1],true)&&
		default_ipv4_is(links[1])&&default_ipv6_is(links[1]),
		"both families restore the preferred route when carrier returns");
	NETWORK_SELFTEST_CHECK(failed,!ipv4_address_delete(links[1],htonl(0xc0000301U))&&
		!ipv6_address_delete(links[1],&preferred_source)&&
		default_ipv4_is(links[2])&&default_ipv6_is(links[2]),
		"both families bypass a default route without a source address");
	goto done;
setup_failed:
	NETWORK_SELFTEST_CHECK(failed,false,"configure default route test links");
done:
	for(size_t i=0;i<ARRAY_SIZE(links);i++)if(links[i]){
		if(links[i]->registered)(void)netdev_unregister(links[i]);
		netdev_put(links[i]);
	}
	return failed;
}

static int ipv4_test_fragment_receive(
	net_device*dev,uint32_t source,uint32_t destination,
	uint16_t identification,size_t offset,bool more,
	const void*data,size_t data_length
){
	struct iphdr*header;
	uint8_t*packet;
	size_t total=sizeof(*header)+data_length;
	int r;
	if(unlikely(
		!dev||(!data&&data_length)||(offset&7U)||offset>0xffffU||
		data_length>UINT16_MAX-sizeof(*header)||
		offset>UINT16_MAX-sizeof(*header)-data_length
	))RET(EINVAL);
	packet=zalloc(total);
	if(unlikely(!packet))RET(ENOMEM);
	header=(struct iphdr*)packet;
	header->version=IPVERSION;
	header->ihl=sizeof(*header)/4U;
	header->tot_len=htons((uint16_t)total);
	header->id=htons(identification);
	header->frag_off=htons((uint16_t)(offset/8U)|(more?IP_MF:0));
	header->ttl=64;
	header->protocol=IPPROTO_UDP;
	header->saddr=source;
	header->daddr=destination;
	if(data_length)memcpy(packet+sizeof(*header),data,data_length);
	header->check=internet_checksum(header,sizeof(*header));
	r=netdev_receive(dev,ETH_P_IP,packet,total);
	free(packet);
	return r;
}

static int ipv4_test_udp_checksum(
	uint32_t source,uint32_t destination,void*packet,size_t length
){
	inet_flow flow={0};
	uint16_t checksum;
	inet_address_set_ipv4(&flow.local.address,source);
	inet_address_set_ipv4(&flow.remote.address,destination);
	CHKRET(inet_flow_checksum(&flow,IPPROTO_UDP,packet,length,&checksum));
	((struct udphdr*)packet)->check=checksum?:UINT16_MAX;
	return 0;
}

int network_selftest_ipv4(void){
	static const uint8_t output_payload[121]={
		0x49,0x50,0x76,0x34,0x20,0x66,0x72,0x61,
		0x67,0x6d,0x65,0x6e,0x74,0x61,0x74,0x69,
		0x6f,0x6e,
	};
	static const uint8_t input_payload[]="out-of-order ipv4 fragments";
	const uint32_t local=htonl(0xc0000201U);
	const uint32_t peer=htonl(0xc0000202U);
	const uint32_t mask=htonl(0xffffff00U);
	const uint32_t broadcast=htonl(0xc00002ffU);
	const in_port_t output_port=htons(41234);
	const in_port_t input_port=htons(41235);
	struct{
		struct udphdr header;
		uint8_t data[sizeof(input_payload)];
	}__attribute__((packed))input={0};
	net_device*dev=NULL;
	file*sender=NULL,*receiver=NULL,*udp_error=NULL,*failed_connection=NULL;
	ipv4_test_state*state=NULL;
	bool registered=false,address_added=false;
	int failed=default_route_failover(),socket_error=0;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	check(ipv4_address_usable(htonl(0xc000020aU),24),
		"accept a usable IPv4 host address");
	check(ipv4_address_usable(htonl(0xc0000200U),31)&&
		ipv4_address_usable(htonl(0xc0000201U),31),
		"accept both addresses of an IPv4 point-to-point prefix");
	check(ipv4_address_usable(htonl(0xc000020aU),32)&&
		ipv4_address_usable(htonl(0xc0000200U),32),
		"accept the only address of an IPv4 /32 prefix");
	check(!ipv4_address_usable(htonl(0x7f000001U),8)&&
		!ipv4_address_usable(htonl(0xe0000001U),24)&&
		!ipv4_address_usable(htonl(0xf0000001U),24)&&
		!ipv4_address_usable(htonl(0xc0000200U),24)&&
		!ipv4_address_usable(htonl(0xc00002ffU),24)&&
		!ipv4_address_usable(htonl(0xc0000200U),30)&&
		!ipv4_address_usable(htonl(0xc0000203U),30)&&
		!ipv4_address_usable(htonl(0xc000020aU),0),
		"reject unusable IPv4 host addresses");

	dev=netdev_alloc(sizeof(*state),"ipv4t0",&ipv4_test_ops);
	check(dev!=NULL,"allocate an IPv4 fragmentation test interface");
	if(!dev)goto done;
	state=netdev_priv(dev);
	dev->type=ARPHRD_LOOPBACK;
	dev->flags|=NETDEV_F_LOOPBACK;
	registered=netdev_register(dev)==0;
	check(registered,"register an IPv4 fragmentation test interface");
	if(!registered)goto done;
	check(
		netdev_set_mtu(dev,IPV4_TEST_MTU)==0&&netdev_set_up(dev,true)==0,
		"configure a minimum-MTU IPv4 test interface"
	);
	{
		file *bootstrap = NULL;
		int enabled = 1, ifindex = (int)dev->ifindex;
		socket_buffer option = { .address = (uintn_t)&enabled,
					 .length = sizeof(enabled) };
		struct sockaddr_in local_address = { .sin_family = AF_INET,
						     .sin_port = htons(41236) };
		struct sockaddr_in remote_address = {
			.sin_family = AF_INET,
			.sin_port = htons(67),
			.sin_addr = { .s_addr = htonl(INADDR_BROADCAST) }
		};
		socket_address bind_address = { .length =
							sizeof(local_address) };
		socket_iovec iov = { .base = (uintn_t)input_payload,
				     .length = sizeof(input_payload) };
		socket_message message = { .iov = &iov,
					   .iov_count = 1,
					   .length = sizeof(input_payload),
					   .has_name = true,
					   .flags = MSG_DONTWAIT };
		size_t sent = 0;
		memcpy(bind_address.data, &local_address,
		       sizeof(local_address));
		message.name.length = sizeof(remote_address);
		memcpy(message.name.data, &remote_address,
		       sizeof(remote_address));
		check(socket_create_file(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0,
					 &bootstrap) == 0,
		      "create an unconfigured IPv4 bootstrap socket");
		if (bootstrap) {
			socket *sock = socket_from_file(bootstrap);
			option.address = (uintn_t)&ifindex;
			check(socket_setsockopt(sock, SOL_SOCKET,
						SO_BINDTOIFINDEX,
						&option) == 0 &&
				      socket_bind(sock, &bind_address) == 0,
			      "bind IPv4 bootstrap interface and port");
			check(socket_sendmsg(sock, &message, &sent) == EACCES &&
				      state->fragments == 0,
			      "reject IPv4 bootstrap broadcast without permission");
			option.address = (uintn_t)&enabled;
			check(socket_setsockopt(sock, SOL_SOCKET, SO_BROADCAST,
						&option) == 0,
			      "enable IPv4 bootstrap broadcasts");
			check(ipv4_output(
				      IPPROTO_TCP, 0, htonl(INADDR_BROADCAST),
				      input_payload, sizeof(input_payload), 64,
				      dev->ifindex, true) == EADDRNOTAVAIL &&
				      state->fragments == 0,
			      "reject non-UDP bootstrap traffic with source zero");
			struct udphdr dhcp_header={
				.source=htons(68),.dest=htons(67),
				.len=htons(sizeof(dhcp_header)),
			};
			check(ipv4_output(
				      IPPROTO_UDP,0,htonl(INADDR_BROADCAST),
				      &dhcp_header,sizeof(dhcp_header),64,
				      dev->ifindex,true)==0&&state->fragments==1&&
				      state->source==0,
				      "allow a zero-source DHCP bootstrap broadcast on its bound interface");
			memzero(state,sizeof(*state));
			check(socket_sendmsg(sock, &message, &sent) ==
					      EADDRNOTAVAIL &&
				      state->fragments == 0,
			      "reject non-DHCP UDP broadcast with source zero");
			check(socket_sendmsg(sock, &message, &sent) ==
					      EADDRNOTAVAIL &&
				      state->fragments == 0,
				      "reject another zero-source UDP broadcast");
			file_unref(bootstrap);
		}
		memzero(state, sizeof(*state));
	}
	address_added=ipv4_address_add(dev,local,mask,broadcast)==0;
	check(address_added,"configure the IPv4 fragmentation test address");
	if(!address_added)goto done;
	check(
		socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&sender)==0,
		"create an IPv4 fragmentation sender"
	);
	if(sender){
		struct sockaddr_in destination={
			.sin_family=AF_INET,
			.sin_port=output_port,
			.sin_addr={.s_addr=peer},
		};
		socket_iovec iov={
			.base=(uintn_t)output_payload,
			.length=sizeof(output_payload),
		};
		socket_message message={
			.iov=&iov,
			.iov_count=1,
			.length=sizeof(output_payload),
			.has_name=true,
		};
		size_t sent=0;
		message.name.length=sizeof(destination);
		memcpy(message.name.data,&destination,sizeof(destination));
		check(
			socket_sendmsg(socket_from_file(sender),&message,&sent)==0&&
			sent==sizeof(output_payload),
			"send an IPv4 UDP datagram larger than the path MTU"
		);
		check(
			!state->invalid&&state->fragments==3&&state->saw_last&&
			state->packet_length==sizeof(struct udphdr)+sizeof(output_payload),
			"emit bounded, aligned IPv4 fragments with one identification"
		);
		if(state->packet_length>=sizeof(struct udphdr)){
			struct udphdr*header=(struct udphdr*)state->packet;
			check(
				header->dest==output_port&&ntohs(header->len)==state->packet_length&&
				!memcmp(state->packet+sizeof(*header),output_payload,sizeof(output_payload)),
				"preserve the complete UDP datagram across IPv4 output fragments"
			);
		}
	}
	check(
		socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&receiver)==0,
		"create an IPv4 fragment reassembly receiver"
	);
	if(receiver){
		struct sockaddr_in local_address={
			.sin_family=AF_INET,
			.sin_port=input_port,
			.sin_addr={.s_addr=local},
		};
		socket_address address={.length=sizeof(local_address)};
		uint8_t output[sizeof(input_payload)]={0};
		socket_iovec iov={.base=(uintn_t)output,.length=sizeof(output)};
		socket_message message={
			.iov=&iov,
			.iov_count=1,
			.length=sizeof(output),
			.flags=MSG_DONTWAIT,
		};
		size_t received=0;
		memcpy(address.data,&local_address,sizeof(local_address));
		input.header.source=htons(41236);
		input.header.dest=input_port;
		input.header.len=htons(sizeof(input));
		memcpy(input.data,input_payload,sizeof(input_payload));
		check(
			ipv4_test_udp_checksum(peer,local,&input,sizeof(input))==0&&
			socket_bind(socket_from_file(receiver),&address)==0,
			"bind an IPv4 fragment reassembly receiver"
		);
		check(
			ipv4_test_fragment_receive(
				dev,peer,local,0x4a51,16,false,
				(const uint8_t*)&input+16,sizeof(input)-16
			)==0&&ipv4_test_fragment_receive(
				dev,peer,local,0x4a51,0,true,&input,16
			)==0,
			"accept out-of-order IPv4 fragments"
		);
		check(
			socket_recvmsg(socket_from_file(receiver),&message,&received)==0&&
			received==sizeof(input_payload)&&!memcmp(output,input_payload,sizeof(output)),
			"deliver one UDP datagram after IPv4 fragment reassembly"
		);
		check(
			ipv4_test_fragment_receive(
				dev,peer,local,0x4a52,0,true,&input,16
			)==0&&ipv4_test_fragment_receive(
				dev,peer,local,0x4a52,8,false,
				(const uint8_t*)&input+8,sizeof(input)-8
			)==EPROTO,
			"reject and discard overlapping IPv4 fragments"
		);
	}
	check(
		socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&udp_error)==0,
		"create an IPv4 UDP ICMP-error socket"
	);
	if(udp_error){
		struct sockaddr_in destination={
			.sin_family=AF_INET,
			.sin_port=htons(41498),
			.sin_addr={.s_addr=peer},
		};
		struct sockaddr_in local_socket={0};
		socket_address address={.length=sizeof(destination)};
		socket_address local_address={.length=sizeof(local_socket)};
		struct{
			struct iphdr outer;
			struct icmphdr icmp;
			struct iphdr quoted_ip;
			struct udphdr quoted_udp;
		}__attribute__((packed))packet={0};
		socket_buffer option={
			.address=(uintn_t)&socket_error,
			.length=sizeof(socket_error),
		};
		socklen_t option_length=sizeof(socket_error);
		memcpy(address.data,&destination,sizeof(destination));
		check(
			socket_connect(socket_from_file(udp_error),&address,0)==0&&
			socket_getname(
				socket_from_file(udp_error),&local_address,false
			)==0,
			"connect an IPv4 UDP socket before an ICMP error"
		);
		memcpy(&local_socket,local_address.data,sizeof(local_socket));
		packet.outer.version=IPVERSION;
		packet.outer.ihl=sizeof(packet.outer)/4U;
		packet.outer.tot_len=htons(sizeof(packet));
		packet.outer.ttl=64;
		packet.outer.protocol=IPPROTO_ICMP;
		packet.outer.saddr=peer;
		packet.outer.daddr=local;
		packet.quoted_ip.version=IPVERSION;
		packet.quoted_ip.ihl=sizeof(packet.quoted_ip)/4U;
		packet.quoted_ip.tot_len=htons(
			sizeof(packet.quoted_ip)+sizeof(packet.quoted_udp)
		);
		packet.quoted_ip.frag_off=htons(IP_DF);
		packet.quoted_ip.ttl=64;
		packet.quoted_ip.protocol=IPPROTO_UDP;
		packet.quoted_ip.saddr=local;
		packet.quoted_ip.daddr=peer;
		packet.quoted_udp.source=local_socket.sin_port;
		packet.quoted_udp.dest=destination.sin_port;
		packet.quoted_udp.len=htons(sizeof(packet.quoted_udp));
		packet.icmp.type=ICMP_DEST_UNREACH;
		packet.icmp.code=ICMP_PORT_UNREACH;
		packet.icmp.checksum=internet_checksum(
			&packet.icmp,sizeof(packet)-sizeof(packet.outer)
		);
		packet.outer.check=internet_checksum(
			&packet.outer,sizeof(packet.outer)
		);
		check(
			netdev_receive(dev,ETH_P_IP,&packet.outer,sizeof(packet))==0&&
			has_bit(file_poll(udp_error,NULL),POLLERR),
			"report an IPv4 ICMP port error through UDP poll"
		);
		check(
			socket_getsockopt(
				socket_from_file(udp_error),SOL_SOCKET,SO_ERROR,
				&option,&option_length
			)==0&&socket_error==ECONNREFUSED,
			"deliver an IPv4 ICMP port error through UDP SO_ERROR"
		);
	}
	check(
		socket_create_file(
			AF_INET,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP,
			&failed_connection
		)==0,
		"create a nonblocking IPv4 TCP socket"
	);
	if(failed_connection){
		/*
		 * The refusal has to come back over a device that actually loops
		 * packets. This fixture's interface only re-injects the UDP
		 * fragments it is built for and drops everything else, so a SYN
		 * sent to its address would never be answered.
		 */
		struct sockaddr_in destination={
			.sin_family=AF_INET,
			.sin_port=htons(41499),
			.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
		};
		socket_address address={.length=sizeof(destination)};
		socket_buffer option={
			.address=(uintn_t)&socket_error,
			.length=sizeof(socket_error),
		};
		socklen_t option_length=sizeof(socket_error);
		uint32_t events;
		memcpy(address.data,&destination,sizeof(destination));
		check(
			socket_connect(
				socket_from_file(failed_connection),&address,SOCK_NONBLOCK
			)==EINPROGRESS,
			"start a nonblocking TCP connection to a closed port"
		);
		events=file_poll(failed_connection,NULL);
		check(
			has_bit(events,POLLERR)&&has_bit(events,POLLOUT),
			"report an asynchronous TCP connection error through poll"
		);
		check(
			socket_getsockopt(
				socket_from_file(failed_connection),SOL_SOCKET,SO_ERROR,
				&option,&option_length
			)==0&&socket_error==ECONNREFUSED,
			"consume an asynchronous TCP connection error through SO_ERROR"
		);
		check(
			!has_bit(file_poll(failed_connection,NULL),POLLERR),
			"clear TCP poll error readiness after SO_ERROR"
		);
	}

	done:
	if(sender)file_unref(sender);
	if(receiver)file_unref(receiver);
	if(udp_error)file_unref(udp_error);
	if(failed_connection)file_unref(failed_connection);
	if(address_added)(void)ipv4_address_delete(dev,local);
	if(registered)(void)netdev_unregister(dev);
	if(dev)netdev_put(dev);
	#undef check
	return failed?EIO:0;
}
