/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Network interface framework self-tests.
 */

#define TAG "network-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<linux/filter.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/ethernet.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include"../../../network/ipv4/ipv4-private.h"
#include"network-selftest-private.h"

typedef struct netdev_test_state{
	net_device *dev;
	completion carrier_release;
	unsigned carrier_changes;
	unsigned carrier_after_remove;
	unsigned remove_calls;
	unsigned opened;
	unsigned stopped;
	unsigned transmitted;
	unsigned retry_eagain;
	unsigned received;
	int remove_result;
	int stop_error;
	bool removed;
	size_t transmitted_length;
	uint8_t transmitted_packet[ETH_ZLEN];
}netdev_test_state;

static const net_device_ops netdev_test_ops;

static void netdev_test_carrier_changed(net_device*dev){
	if(dev->ops!=&netdev_test_ops)return;
	netdev_test_state*state=netdev_priv(dev);
	(void)wait_for_completion(&state->carrier_release);
	state->carrier_changes++;
	if(state->removed)state->carrier_after_remove++;
}

static void netdev_test_unregister(net_device*dev){
	if(dev->ops!=&netdev_test_ops)return;
	((netdev_test_state*)netdev_priv(dev))->removed=true;
}

static void netdev_test_remove_during_carrier(net_device*dev){
	if(dev->ops!=&netdev_test_ops)return;
	netdev_test_state*state=netdev_priv(dev);
	state->remove_calls++;
	state->remove_result=netdev_unregister(dev);
	netdev_test_carrier_hook=NULL;
}

static netdev_unregister_notifier netdev_test_notifier={
	.notify=netdev_test_unregister,
	.changed=netdev_test_carrier_changed,
};

static int netdev_test_open(net_device*dev){
	((netdev_test_state*)netdev_priv(dev))->opened++;
	return netdev_set_carrier(dev,true);
}

static int netdev_test_stop(net_device*dev){
	netdev_test_state*state=netdev_priv(dev);
	state->stopped++;
	return state->stop_error;
}

static int netdev_test_xmit(
	net_device*dev,const void*packet,size_t length
){
	netdev_test_state*state=netdev_priv(dev);
	if(state->retry_eagain){
		state->retry_eagain--;
		return EAGAIN;
	}
	state->transmitted++;
	state->transmitted_length=MIN(length,sizeof(state->transmitted_packet));
	memcpy(state->transmitted_packet,packet,state->transmitted_length);
	return 0;
}

static const net_device_ops netdev_test_ops={
	.open=netdev_test_open,
	.stop=netdev_test_stop,
	.start_xmit=netdev_test_xmit,
};

static int netdev_ref_xmit(net_device*dev,const void*packet,size_t length){
	(void)dev;
	(void)packet;
	(void)length;
	return 0;
}

static const net_device_ops netdev_ref_ops={
	.start_xmit=netdev_ref_xmit,
};

static bool netdev_test_name_rejected(const char*name){
	net_device*dev;
	errno=0;
	dev=netdev_alloc(0,name,&netdev_test_ops);
	if(dev)netdev_put(dev);
	return !dev&&errno==EINVAL;
}

static int netdev_test_receive(
	net_device*dev,uint16_t protocol,
	const void*packet,size_t length,const net_packet_info*info,void*private
){
	netdev_test_state*state=private;
	(void)protocol;
	(void)packet;
	(void)length;
	(void)info;
	if (dev != state->dev)
		return ENOPROTOOPT;
	state->received++;
	return 0;
}

int network_selftest_netdevice(void){
	static const uint8_t packet[]={0xde,0xad,0xbe,0xef};
	net_device*dev=NULL,*duplicate=NULL,*found=NULL;
	netdev_test_state*state;
	net_packet_handler handler={
		.protocol=0x0800,
		.receive=netdev_test_receive,
	};
	net_device_info info;
	size_t count=0;
	int failed=0;
	file*cooked_file=NULL,*raw_file=NULL,*disabled_file=NULL,*filtered_file=NULL;
	file*zero_bind_file=NULL;
	ipv4_route_info test_route={0};
	uint32_t fixture_address = htonl(0xc6336401U);
	uint32_t test_primary=htonl(0xc0000201U);
	uint32_t test_secondary=htonl(0xc0000202U);
	uint32_t test_owned=htonl(0xc0000203U);
	uint32_t test_mask=htonl(0xffffff00U);
	uint32_t test_owned_mask=htonl(0xfffff000U);
	uint32_t test_broadcast=htonl(0xc00002ffU);
	uint32_t test_owned_broadcast=htonl(0xc0000fffU);
	uint32_t test_neighbour=htonl(0xc00002feU);
	uint8_t test_peer[ETH_ALEN]={0x02,0,0,0,0,0x42};
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	check(
		netdev_register_unregister_notifier(&netdev_test_notifier)==0,
		"register a network change notifier"
	);
	check(
		netdev_test_name_rejected("bad name")&&
		netdev_test_name_rejected("bad/name")&&
		netdev_test_name_rejected("bad:name")&&
		netdev_test_name_rejected(".."),
		"reject Linux-invalid network interface names"
	);
	dev=netdev_alloc(sizeof(*state),"ntest0",&netdev_test_ops);
	duplicate=netdev_alloc(0,"ntest0",&netdev_test_ops);
	check(dev&&duplicate,"allocate network interfaces");
	if(dev&&duplicate){
		state=netdev_priv(dev);
		state->dev = dev;
		completion_init(&state->carrier_release,"netdev-test-carrier");
		dev->type=ARPHRD_ETHER;
		dev->addr_len=ETH_ALEN;
		memcpy(dev->dev_addr,(uint8_t[]){0x02,0,0,0,0,0x41},ETH_ALEN);
		/* IPv6 discovery would claim ALLMULTI and transmit DAD probes. */
		dev->flags|=NETDEV_F_BROADCAST;
		handler.private=state;
		check(netdev_register(dev)==0,"register an interface");
		check(netdev_register(duplicate)==EEXIST,"reject a duplicate name");
		check(
			ipv4_address_add(dev, fixture_address, htonl(0xffffff00U),
					 htonl(0xc63364ffU)) == 0,
			"configure the fixture before publishing an UP interface"
		);
		check(
			netdev_xmit(dev,packet,sizeof(packet))==ENETDOWN,
			"reject transmit while down"
		);
		check(
			net_packet_handler_register(&handler)==0,
			"register a receive protocol"
		);
		check(
			netdev_set_up(dev,true)==0&&state->opened==1,
			"open an interface"
		);
		/* Force the open notification to finish before dropping carrier. */
		complete_all(&state->carrier_release);
		flush_workqueue(system_wq);
		state->carrier_changes=0;
		check(
			netdev_set_carrier(dev,false)==0,
			"drop the carrier"
		);
		(void)flush_workqueue(system_wq);
		check(
			state->carrier_changes==1,
			"notify kernel users when the carrier drops"
		);
		check(
			netdev_set_carrier(dev,true)==0,
			"raise the carrier"
		);
		(void)flush_workqueue(system_wq);
		check(
			state->carrier_changes==2,
			"notify kernel users when the carrier returns"
		);
		check(netdev_tx_stop(dev)==0,"stop a transmit queue");
		check(
			netdev_xmit(dev,packet,sizeof(packet))==EAGAIN,
			"reject transmit while the hardware queue is stopped"
		);
		check(netdev_tx_wake(dev)==0,"wake a transmit queue");
		check(
			ipv6_link_local_ensure(dev)==EAFNOSUPPORT,
			"keep IPv6 discovery out of the queue and receive-filter fixture"
		);
		check(
			netdev_xmit(dev,packet,sizeof(packet))==0&&state->transmitted==1,
			"resume transmit after the hardware queue wakes"
		);
		state->retry_eagain=1;
		check(
			netdev_xmit_ex(dev,packet,sizeof(packet),false,20)==0&&
			state->transmitted==2,
			"retry a transient transmit-full result within one deadline"
		);
		{
			struct ifreq ioctl_request={0};
			strlcpy(ioctl_request.ifr_name,"ntest0",sizeof(ioctl_request.ifr_name));
			check(
				netdev_ioctl(NULL,SIOCGIFMETRIC,(uint64_t)(uintptr_t)&ioctl_request,NULL,NULL)==0&&
				ioctl_request.ifr_metric==0,
				"return the Linux default interface metric"
			);
			memzero(&ioctl_request.ifr_map,sizeof(ioctl_request.ifr_map));
			check(
				netdev_ioctl(NULL,SIOCGIFMAP,(uint64_t)(uintptr_t)&ioctl_request,NULL,NULL)==0&&
				!ioctl_request.ifr_map.mem_start&&!ioctl_request.ifr_map.mem_end&&
				!ioctl_request.ifr_map.base_addr&&!ioctl_request.ifr_map.irq&&
				!ioctl_request.ifr_map.dma&&!ioctl_request.ifr_map.port,
				"return zero mapping data for a software interface"
			);
			check(
				netdev_ioctl(NULL,SIOCSIFMETRIC,(uint64_t)(uintptr_t)&ioctl_request,NULL,NULL)==EOPNOTSUPP&&
				netdev_ioctl(NULL,SIOCSIFMAP,(uint64_t)(uintptr_t)&ioctl_request,NULL,NULL)==EOPNOTSUPP,
				"reject unsupported interface metric and mapping updates"
			);
		}
		{
			static const uint16_t test_protocol=0x88b5;
			static const uint8_t peer_mac[ETH_ALEN]={
				0x02,0,0,0,0,0x42,
			};
			static const uint8_t multicast_mac[ETH_ALEN]={
				0x01,0,0,0,0,1,
			};
			static const uint8_t payload[]={0x70,0x61,0x63,0x6b,0x65,0x74};
			uint8_t frame[ETH_HLEN+sizeof(payload)];
			uint8_t multicast_frame[ETH_HLEN+sizeof(payload)];
			struct sockaddr_ll bind_address={
				.sll_family=AF_PACKET,
				.sll_protocol=htons(test_protocol),
				.sll_ifindex=0,
			};
			socket_address address={.length=sizeof(bind_address)};
			socket_message message;
			socket_iovec iov;
			uint8_t output[sizeof(frame)];
			size_t read=0,sent=0;
			memcpy(address.data,&bind_address,sizeof(bind_address));
			check(
				socket_create_file(AF_PACKET,SOCK_DGRAM|SOCK_NONBLOCK,htons(test_protocol),&cooked_file)==0,
				"create a cooked packet socket"
			);
			check(
				socket_create_file(AF_PACKET,SOCK_RAW|SOCK_NONBLOCK,htons(ETH_P_ALL),&raw_file)==0,
				"create a raw packet socket"
			);
			check(
				socket_create_file(AF_PACKET,SOCK_RAW|SOCK_NONBLOCK,0,&disabled_file)==0,
				"create a protocol-zero packet socket"
			);
			check(
				socket_create_file(AF_PACKET,SOCK_RAW|SOCK_NONBLOCK,
					htons(test_protocol),&zero_bind_file)==0,
				"create a packet socket for a protocol-zero bind"
			);
			if(cooked_file&&raw_file&&disabled_file&&zero_bind_file){
				bind_address.sll_ifindex=(int)dev->ifindex;
				memcpy(address.data,&bind_address,sizeof(bind_address));
				check(
					socket_bind(socket_from_file(cooked_file),&address)==0&&
					socket_bind(socket_from_file(raw_file),&address)==0,
					"bind packet sockets"
				);
				bind_address.sll_protocol=0;
				memcpy(address.data,&bind_address,sizeof(bind_address));
				check(
					socket_bind(socket_from_file(disabled_file),&address)==0&&
					socket_bind(socket_from_file(zero_bind_file),&address)==0,
					"bind protocol zero without clearing the socket protocol"
				);
				bind_address.sll_protocol=htons(test_protocol);
				memcpy(address.data,&bind_address,sizeof(bind_address));
				memcpy(frame,dev->dev_addr,ETH_ALEN);
				memcpy(frame+ETH_ALEN,peer_mac,ETH_ALEN);
				*(uint16_t*)(frame+12)=htons(test_protocol);
				memcpy(frame+ETH_HLEN,payload,sizeof(payload));
				check(
					ethernet_receive(dev,frame,sizeof(frame))==0,
					"deliver a frame to packet sockets"
				);
				memzero(output,sizeof(output));read=0;
				check(
					file_read(cooked_file,output,sizeof(output),&read)==0&&
					read==sizeof(payload)&&!memcmp(output,payload,sizeof(payload)),
					"strip Ethernet headers from cooked receive"
				);
				memzero(output,sizeof(output));read=0;
				check(
					file_read(raw_file,output,sizeof(output),&read)==0&&
					read==sizeof(frame)&&!memcmp(output,frame,sizeof(frame)),
					"preserve Ethernet headers for raw receive"
				);
				memzero(output,sizeof(output));read=0;
				check(
					file_read(zero_bind_file,output,sizeof(output),&read)==0&&
					read==sizeof(frame)&&!memcmp(output,frame,sizeof(frame)),
					"keep the socket protocol when binding with protocol zero"
				);
				memcpy(multicast_frame,multicast_mac,ETH_ALEN);
				memcpy(multicast_frame+ETH_ALEN,peer_mac,ETH_ALEN);
				*(uint16_t*)(multicast_frame+12)=htons(test_protocol);
				memcpy(multicast_frame+ETH_HLEN,payload,sizeof(payload));
				check(
					ethernet_receive(dev,multicast_frame,sizeof(multicast_frame))==EHOSTUNREACH,
					"drop multicast without an active receive filter"
				);
				check(
					netdev_change_rx_mode(dev,NETDEV_F_ALLMULTI,1)==0&&
					ethernet_receive(dev,multicast_frame,sizeof(multicast_frame))==0&&
					netdev_change_rx_mode(dev,NETDEV_F_ALLMULTI,-1)==0,
					"receive multicast after enabling all-multicast"
				);
				memzero(output,sizeof(output));
				read=0;
				check(
					file_read(cooked_file,output,sizeof(output),&read)==0&&
					read==sizeof(payload)&&!memcmp(output,payload,sizeof(payload)),
					"deliver filtered multicast to cooked packet sockets"
				);
				memzero(output,sizeof(output));
				read=0;
				check(
					file_read(raw_file,output,sizeof(output),&read)==0&&
					read==sizeof(multicast_frame)&&
					!memcmp(output,multicast_frame,sizeof(multicast_frame)),
					"deliver filtered multicast to raw packet sockets"
				);
				memzero(output,sizeof(output));read=0;
				check(
					file_read(disabled_file,output,sizeof(output),&read)==EAGAIN&&read==0,
					"protocol-zero packet bind suppresses receive delivery"
				);
				check(
					socket_create_file(AF_PACKET,SOCK_RAW|SOCK_NONBLOCK,htons(test_protocol),&filtered_file)==0&&
					socket_bind(socket_from_file(filtered_file),&address)==0,
					"create and bind a filtered packet socket"
				);
				if(filtered_file){
					struct sock_filter instructions[]={
						{BPF_LD|BPF_B|BPF_ABS,0,0,ETH_HLEN},
						{BPF_JMP|BPF_JEQ|BPF_K,0,1,0x70},
						{BPF_RET|BPF_K,0,0,0xffff},
						{BPF_RET|BPF_K,0,0,0},
					};
					struct sock_fprog program={
						.len=sizeof(instructions)/sizeof(instructions[0]),
						.filter=instructions,
					};
					socket_buffer filter_option={
						.address=(uintn_t)&program,
						.length=sizeof(program),
					};
					frame[ETH_HLEN]=0x70;
					check(
						socket_setsockopt(socket_from_file(filtered_file),
							SOL_SOCKET,SO_ATTACH_FILTER,&filter_option)==0&&
						ethernet_receive(dev,frame,sizeof(frame))==0,
						"attach a packet socket filter and accept a match"
					);
					memzero(output,sizeof(output));read=0;
					check(
						file_read(filtered_file,output,sizeof(output),&read)==0&&
						read==sizeof(frame),
						"deliver a matching frame through an attached filter"
					);
					frame[ETH_HLEN]=0x71;
					check(
						ethernet_receive(dev,frame,sizeof(frame))==0,
						"receive a frame through the filter protocol"
					);
					memzero(output,sizeof(output));read=0;
					check(
						file_read(filtered_file,output,sizeof(output),&read)==EAGAIN&&read==0,
						"drop a frame rejected by the attached filter"
					);
					check(
						socket_setsockopt(socket_from_file(filtered_file),
							SOL_SOCKET,SO_DETACH_FILTER,&filter_option)==0&&
						ethernet_receive(dev,frame,sizeof(frame))==0,
						"detach a packet socket filter"
					);
					memzero(output,sizeof(output));read=0;
					check(
						file_read(filtered_file,output,sizeof(output),&read)==0&&
						read==sizeof(frame),
						"deliver frames after detaching the filter"
					);
				}
				/*
				 * The filter block also queued its frames on the
				 * unfiltered sockets; drain them so the transmit
				 * check below sees only its own frame.
				 */
				for(unsigned drained=0;drained<8;drained++){
					memzero(output,sizeof(output));read=0;
					if(file_read(raw_file,output,sizeof(output),&read)==EAGAIN)break;
				}
				for(unsigned drained=0;drained<8;drained++){
					memzero(output,sizeof(output));read=0;
					if(file_read(cooked_file,output,sizeof(output),&read)==EAGAIN)break;
				}
				check(
					file_read(raw_file,output,sizeof(output),&read)==EAGAIN&&
					file_read(cooked_file,output,sizeof(output),&read)==EAGAIN,
					"drain the unfiltered receive queues"
				);
				memzero(&message,sizeof(message));
				iov=(socket_iovec){
					.base=(uintn_t)payload,
					.length=sizeof(payload),
				};
				message=(socket_message){
					.iov=&iov,
					.iov_count=1,
					.length=sizeof(payload),
					.has_name=true,
				};
				bind_address.sll_halen=ETH_ALEN;
				memcpy(bind_address.sll_addr,peer_mac,ETH_ALEN);
				memcpy(message.name.data,&bind_address,sizeof(bind_address));
				message.name.length=sizeof(bind_address);
				check(
					socket_sendmsg(socket_from_file(cooked_file),&message,&sent)==0&&sent==sizeof(payload),
					"send a cooked packet"
				);
				memcpy(frame,peer_mac,ETH_ALEN);
				memcpy(frame+ETH_ALEN,dev->dev_addr,ETH_ALEN);
				memcpy(frame+ETH_HLEN,payload,sizeof(payload));
				memzero(output,sizeof(output));read=0;
				check(
					file_read(raw_file,output,sizeof(output),&read)==0&&
					read==sizeof(frame)&&!memcmp(output,frame,sizeof(frame)),
					"observe a cooked packet on the outgoing raw socket"
				);
				message.has_name=false,sent=0;
				check(
					socket_sendmsg(socket_from_file(cooked_file),&message,&sent)==EINVAL&&sent==0,
					"reject destination-free cooked Ethernet transmit"
				);
				check(
					netdev_set_flags(dev,NETDEV_F_NOARP,NETDEV_F_NOARP)==0,
					"enable NOARP for cooked packet transmit"
				);
				sent=0;
				check(
					socket_sendmsg(socket_from_file(cooked_file),&message,&sent)==0&&sent==sizeof(payload)&&
					state->transmitted_length==ETH_ZLEN&&
					!memcmp(state->transmitted_packet,(uint8_t[ETH_ALEN]){0},ETH_ALEN)&&
					!memcmp(state->transmitted_packet+ETH_ALEN,dev->dev_addr,ETH_ALEN)&&
					!memcmp(state->transmitted_packet+12,&(uint16_t){htons(test_protocol)},sizeof(uint16_t)),
					"build a zero-destination frame for NOARP cooked transmit"
				);
				check(
					netdev_set_flags(dev,0,NETDEV_F_NOARP)==0,
					"restore Ethernet ARP mode after cooked transmit"
				);
			}
			if(cooked_file)file_unref(cooked_file),cooked_file=NULL;
			if(raw_file)file_unref(raw_file),raw_file=NULL;
			if(disabled_file)file_unref(disabled_file),disabled_file=NULL;
			if(filtered_file)file_unref(filtered_file),filtered_file=NULL;
			if(zero_bind_file)file_unref(zero_bind_file),zero_bind_file=NULL;
		}
		check(
			netdev_xmit(dev,packet,sizeof(packet))==0&&state->transmitted==5,
			"transmit through the driver"
		);
		check(
			netdev_receive(dev,0x0800,packet,sizeof(packet))==0&&state->received==1,
			"dispatch an incoming packet"
		);
		{
			ipv4_address_info primary={0},secondary={0};
			ipv4_address_info owned={0};
			struct ifreq ioctl_request={0};
			uint32_t destination=htonl(0xc0000204U);
			uint8_t hardware[ETH_ALEN]={0};
			uint16_t arp_flags=0;
			check(
				ipv4_address_add(dev,test_primary,test_mask,test_broadcast)==0&&
				ipv4_address_delete(dev, fixture_address) == 0 &&
				ipv4_address_add(dev,test_secondary,test_mask,test_broadcast)==0,
				"add primary and secondary IPv4 addresses"
			);
			check(
				ipv4_address_get(dev,&primary)==0&&
				primary.address==test_primary&&
				ipv4_address_get_exact(dev,test_secondary,&secondary)==0&&
				secondary.address==test_secondary,
				"preserve primary and exact secondary IPv4 lookup"
			);
			check(
				primary.destination==test_primary&&
				ipv4_address_update_destination(dev,destination)==0&&
				ipv4_address_get(dev,&primary)==0&&primary.destination==destination,
				"store and report an IPv4 interface destination address"
			);
			strlcpy(ioctl_request.ifr_name,"ntest0",sizeof(ioctl_request.ifr_name));
			check(
				ipv4_ioctl(NULL,SIOCGIFDSTADDR,(uint64_t)(uintptr_t)&ioctl_request,NULL,NULL)==0&&
				((struct sockaddr_in*)&ioctl_request.ifr_dstaddr)->sin_addr.s_addr==destination,
				"return the IPv4 destination through SIOCGIFDSTADDR"
			);
			memzero(&ioctl_request,sizeof(ioctl_request));
			strlcpy(ioctl_request.ifr_name,"ntest0",sizeof(ioctl_request.ifr_name));
			((struct sockaddr_in*)&ioctl_request.ifr_dstaddr)->sin_family=AF_INET;
			((struct sockaddr_in*)&ioctl_request.ifr_dstaddr)->sin_addr.s_addr=htonl(0xc0000205U);
			check(
				ipv4_ioctl(NULL,SIOCSIFDSTADDR,(uint64_t)(uintptr_t)&ioctl_request,NULL,NULL)==0&&
				ipv4_address_get(dev,&primary)==0&&
				primary.destination==htonl(0xc0000205U),
				"update the IPv4 destination through SIOCSIFDSTADDR"
			);
			memzero(&ioctl_request,sizeof(ioctl_request));
			strlcpy(ioctl_request.ifr_name,"ntest0",sizeof(ioctl_request.ifr_name));
			((struct sockaddr_in*)&ioctl_request.ifr_addr)->sin_family=AF_INET;
			((struct sockaddr_in*)&ioctl_request.ifr_addr)->sin_addr.s_addr=test_secondary;
			check(
				ipv4_ioctl(NULL,SIOCDIFADDR,(uint64_t)(uintptr_t)&ioctl_request,NULL,NULL)==0&&
				ipv4_address_get_exact(dev,test_secondary,&secondary)==EADDRNOTAVAIL&&
				ipv4_address_add(dev,test_secondary,test_mask,test_broadcast)==0,
				"delete and re-add an exact secondary IPv4 address through ioctl"
			);
			check(
				ipv4_address_claim(dev,test_owned,test_mask,test_broadcast,0x1234)==0&&
				ipv4_address_update_owned(
					dev,test_owned,test_owned_mask,test_owned_broadcast,0x1234
				)==0&&ipv4_address_get_exact(dev,test_owned,&owned)==0&&
				owned.netmask==test_owned_mask&&
				ipv4_address_update_owned(
					dev,test_owned,test_mask,test_broadcast,0x5678
				)==EPERM&&ipv4_address_delete_owned(dev,test_owned,0x1234)==0,
				"update an owned IPv4 address without accepting a foreign owner"
			);
			{
				const uint32_t point_to_point=htonl(0xc6336400U);
				const uint32_t point_peer=htonl(0xc6336401U);
				const uint32_t point_mask=htonl(0xfffffffeU);
				ipv4_address_info point={0};
				ipv4_route_info point_route={
					.ifindex=dev->ifindex,
					.destination=0,
					.netmask=0,
					.gateway=point_peer,
					.flags=RTF_UP|RTF_GATEWAY,
				};
				check(
					ipv4_address_add(dev,point_to_point,point_mask,0)==0&&
					ipv4_address_get_exact(dev,point_to_point,&point)==0&&
					!point.broadcast&&point.prefix_length==31,
					"give a point-to-point prefix no broadcast address"
				);
				check(
					ipv4_route_add(&point_route)==0&&
					!ipv4_destination_broadcast(dev,point_peer),
					"reach the peer of a point-to-point prefix as a gateway"
				);
				check(
					ipv4_route_delete(&point_route)==0&&
					ipv4_address_delete(dev,point_to_point)==0,
					"remove the point-to-point address and route"
				);
			}
			test_route=(ipv4_route_info){
				.ifindex=dev->ifindex,
				.destination=htonl(0xc0000200U),
				.netmask=test_mask,
				.source=test_primary,
				.metric=17,
				.mtu=1200,
				.flags=RTF_UP,
			};
			check(
				ipv4_route_add(&test_route)==0,
				"add a canonical IPv4 route with source, metric and MTU"
			);
			{
				ipv4_route_info invalid=test_route;
				invalid.destination=htonl(0xc0000207U);
				check(
					ipv4_route_add(&invalid)==EINVAL,
					"reject an IPv4 route with host bits in its prefix"
				);
			}
			check(
				ipv4_arp_set(dev,test_neighbour,test_peer,ATF_COM|ATF_PERM)==0&&
				ipv4_arp_lookup(dev,test_neighbour,hardware,&arp_flags)==0&&!memcmp(hardware,test_peer,sizeof(hardware))&&
				(arp_flags&(ATF_COM|ATF_PERM))==(ATF_COM|ATF_PERM),
				"store and retrieve a permanent ARP neighbour"
			);
		}
		found=netdev_get_by_name("ntest0");
		check(found==dev,"lookup an interface by name");
		if(found)netdev_put(found),found=NULL;
		{
			net_device*loopback=netdev_get_loopback();
			net_device_info loopback_info;
			net_device*route_device=NULL;
			char loopback_name[NETDEV_NAME_LEN];
			uint32_t source=0,next_hop=0;
			if(loopback&&netdev_get_info(loopback,&loopback_info)==0){
				strlcpy(loopback_name,loopback_info.name,sizeof(loopback_name));
				if(netdev_set_name(loopback,"lo-cache")==0){
					net_device*again=netdev_get_loopback();
					check(
						again==loopback&&
						ipv4_route_resolve(
							test_primary,0,&route_device,
							&source,&next_hop
						)==0&&route_device==loopback&&source==test_primary,
						"cache loopback routing independently of its name"
					);
					if(route_device)netdev_put(route_device);
					if(again)netdev_put(again);
					check(
						netdev_set_name(loopback,loopback_name)==0,
						"restore the loopback interface name"
					);
				}
				netdev_put(loopback);
			}
		}
		check(
			netdev_snapshot(&info,1,&count,NULL)==0&&count==1&&
			info.ifindex==dev->ifindex&&info.stats.rx_packets==6&&
			info.stats.tx_packets==5,
			"snapshot interface state and counters"
		);
		state->carrier_changes=0;
		check(
			netdev_set_up(dev,false)==0&&state->stopped==1,
			"bring an interface down"
		);
		(void)flush_workqueue(system_wq);
		check(
			state->carrier_changes==1&&
			!(dev->flags&NETDEV_F_RUNNING),
			"report carrier off when an interface goes down"
		);
		state->carrier_changes=0;
		check(
			netdev_set_up(dev,true)==0&&state->opened==2,
			"bring an interface back up"
		);
		(void)flush_workqueue(system_wq);
		state->carrier_changes=0;
		state->stop_error=EIO;
		check(
			netdev_unregister(dev)==EIO&&dev->registered&&
			!(dev->flags&NETDEV_F_RUNNING),
			"retain an interface whose stop fails"
		);
		(void)flush_workqueue(system_wq);
		check(
			state->carrier_changes==1,
			"notify carrier off when unregister stop fails"
		);
		state->stop_error=0;
		state->carrier_changes=0;
		check(
			netdev_set_carrier(dev,true)==0,
			"restore carrier after failed unregister"
		);
		(void)flush_workqueue(system_wq);
		state->carrier_changes=0;
		check(
			net_packet_handler_unregister(&handler)==0,
			"unregister a receive protocol"
		);
		state->removed=false;
		state->remove_calls=0;
		state->remove_result=-1;
		netdev_test_carrier_hook=netdev_test_remove_during_carrier;
		check(
			netdev_set_carrier(dev,false)==0&&
			state->remove_calls==1&&state->remove_result==0,
			"remove an interface during a carrier change"
		);
		(void)flush_workqueue(system_wq);
		check(
			state->carrier_after_remove==0,
			"do not report carrier changes after removing an interface"
		);
		check(
			!work_pending(&dev->carrier_work),
			"leave no carrier work queued after removing an interface"
		);
		check(
			state->stopped==3,
			"unregister and stop an interface"
		);
		check(
			netdev_get_by_name("ntest0")==NULL,
			"an unregistered interface is no longer visible"
		);
		{
			ipv4_address_info address={0};
			uint8_t hardware[ETH_ALEN];
			uint16_t arp_flags=0;
			check(
				ipv4_address_get_exact(dev,test_primary,&address)==EADDRNOTAVAIL&&
				ipv4_address_get_exact(dev,test_secondary,&address)==EADDRNOTAVAIL&&
				ipv4_route_delete(&test_route)==ESRCH&&
				ipv4_arp_lookup(dev,test_neighbour,hardware,&arp_flags)==ENXIO,
				"netdev unregister removes IPv4 addresses, routes and ARP state"
			);
		}
	}
	(void)netdev_unregister_unregister_notifier(&netdev_test_notifier);
	{
		net_device*ref_dev=netdev_alloc(0,"nref40",&netdev_ref_ops);
		net_device*resolved=NULL;
		uint32_t address=htonl(0xc0000201U);
		uint32_t target=htonl(0xc000020aU);
		uint32_t source=0,next_hop=0;
		int delta=0;
		bool owned=false;
		bool registered=false,address_added=false;
		check(ref_dev!=NULL,"allocate an isolated IPv4 route fixture");
		if(ref_dev){
			ref_dev->type=ARPHRD_NONE;
			registered=netdev_register(ref_dev)==0;
			check(registered,"register an isolated IPv4 route fixture");
		}
		if(registered){
			address_added=ipv4_address_add(
				ref_dev,address,htonl(0xffffff00U),0
			)==0;
			check(address_added,"configure the IPv4 route source");
		}
		if(address_added){
			netdev_selftest_ref_probe_start(ref_dev);
			check(
				ipv4_route_resolve(
					target,ref_dev->ifindex,&resolved,&source,
					&next_hop
				)==0,"resolve an isolated IPv4 route"
			);
			delta=netdev_selftest_ref_probe_stop();
			owned=resolved==ref_dev&&source==address&&delta==1;
			check(
				owned,
				"acquire exactly one IPv4 route device reference"
			);
			if(resolved==ref_dev&&delta>0)
				while(delta--)netdev_put(resolved);
			check(
				ipv4_address_delete(ref_dev,address)==0,
				"remove the IPv4 route source"
			);
		}
		if(registered)check(
			netdev_unregister(ref_dev)==0,
			"unregister the isolated IPv4 route fixture"
		);
		if(ref_dev)netdev_put(ref_dev);
	}
	if(duplicate)netdev_put(duplicate);
	if(cooked_file)file_unref(cooked_file);
	if(raw_file)file_unref(raw_file);
	if(disabled_file)file_unref(disabled_file);
	if(zero_bind_file)file_unref(zero_bind_file);
	if(dev)netdev_put(dev);

	#undef check
	return failed?EIO:0;
}
