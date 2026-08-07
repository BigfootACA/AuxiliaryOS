/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Network interface and socket framework self-tests.
 */

#define TAG "network-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/ip_icmp.h>
#include<kernel/log.h>
#include<kernel/cmdline.h>
#include<kernel/filesystem.h>
#include<kernel/ipv4.h>
#include<kernel/netdevice.h>
#include<kernel/socket.h>

typedef struct netdev_test_state{
	unsigned opened;
	unsigned stopped;
	unsigned transmitted;
	unsigned received;
}netdev_test_state;

static int netdev_test_open(net_device*dev){
	((netdev_test_state*)netdev_priv(dev))->opened++;
	return netdev_set_carrier(dev,true);
}

static int netdev_test_stop(net_device*dev){
	((netdev_test_state*)netdev_priv(dev))->stopped++;
	return 0;
}

static int netdev_test_xmit(
	net_device*dev,const void*packet,size_t length
){
	netdev_test_state*state=netdev_priv(dev);
	(void)packet;(void)length;
	state->transmitted++;
	return 0;
}

static const net_device_ops netdev_test_ops={
	.open=netdev_test_open,
	.stop=netdev_test_stop,
	.start_xmit=netdev_test_xmit,
};

static int netdev_test_receive(
	net_device*dev,uint16_t protocol,
	const void*packet,size_t length,void*private
){
	netdev_test_state*state=private;
	(void)dev;(void)protocol;(void)packet;(void)length;
	state->received++;
	return 0;
}

typedef struct socket_test_state{
	struct socket_test_state*peer;
	uint8_t data[64];
	size_t length;
}socket_test_state;

#define SOCKET_TEST_FAMILY AF_ALG

static int socket_test_release(socket*sock){
	socket_test_state*state=sock?sock->private:NULL;
	if(!state)return 0;
	if(state->peer&&state->peer->peer==state)state->peer->peer=NULL;
	free(state);
	sock->private=NULL;
	return 0;
}

static int socket_test_pair(socket*first,socket*second){
	socket_test_state*a=first?first->private:NULL;
	socket_test_state*b=second?second->private:NULL;
	if(!a||!b)return EINVAL;
	a->peer=b,b->peer=a;
	return 0;
}

static int socket_test_send(
	socket*sock,socket_message*message,size_t*sent
){
	socket_test_state*state=sock?sock->private:NULL;
	socket_test_state*peer=state?state->peer:NULL;
	if(sent)*sent=0;
	if(!peer)return ENOTCONN;
	if(message->length>sizeof(peer->data))return EMSGSIZE;
	if(socket_message_read(message,0,peer->data,message->length)!=0)
		return EFAULT;
	peer->length=message->length;
	if(sent)*sent=message->length;
	return 0;
}

static int socket_test_recv(
	socket*sock,socket_message*message,size_t*received
){
	socket_test_state*state=sock?sock->private:NULL;
	size_t take;
	if(received)*received=0;
	if(!state)return EINVAL;
	take=MIN(state->length,message->length);
	if(socket_message_write(message,0,state->data,take)!=0)return EFAULT;
	if(take<state->length)
		memmove(state->data,state->data+take,state->length-take);
	state->length-=take;
	if(received)*received=take;
	return 0;
}

static const socket_operations socket_test_ops={
	.release=socket_test_release,
	.socketpair=socket_test_pair,
	.sendmsg=socket_test_send,
	.recvmsg=socket_test_recv,
};

static int socket_test_create(socket*sock,int protocol){
	(void)protocol;
	if(!(sock->private=zalloc(sizeof(socket_test_state))))return ENOMEM;
	sock->ops=&socket_test_ops;
	return 0;
}

static socket_family socket_test_family={
	.family=SOCKET_TEST_FAMILY,
	.create=socket_test_create,
};

int network_selftest(void){
	static const uint8_t packet[]={0xde,0xad,0xbe,0xef};
	static const char payload[]="socket framework";
	net_device*dev=NULL,*duplicate=NULL,*found=NULL;
	netdev_test_state*state;
	net_packet_handler handler={
		.protocol=0x0800,
		.receive=netdev_test_receive,
	};
	net_device_info info;
	file*first=NULL,*second=NULL,*single=NULL;
	socket*sock;
	socket_buffer option;
	socklen_t option_length;
	char output[64]={0};
	int option_value=0;
	size_t count=0;
	int failed=0;
	net_device*loop=NULL;
	file*icmp_file=NULL;
	#define check(condition,message) do{ \
		if(!(condition)){failed++;log_error("failed: %s",message);} \
	}while(0)

	dev=netdev_alloc(sizeof(*state),"ntest0",&netdev_test_ops);
	duplicate=netdev_alloc(0,"ntest0",&netdev_test_ops);
	check(dev&&duplicate,"allocate network interfaces");
	if(dev&&duplicate){
		state=netdev_priv(dev);
		handler.private=state;
		check(netdev_register(dev)==0,"register an interface");
		check(netdev_register(duplicate)==EEXIST,"reject a duplicate name");
		check(netdev_xmit(dev,packet,sizeof(packet))==ENETDOWN,
			"reject transmit while down");
		check(net_packet_handler_register(&handler)==0,
			"register a receive protocol");
		check(netdev_set_up(dev,true)==0&&state->opened==1,
			"open an interface");
		check(netdev_xmit(dev,packet,sizeof(packet))==0&&
			state->transmitted==1,"transmit through the driver");
		check(netdev_receive(dev,0x0800,packet,sizeof(packet))==0&&
			state->received==1,"dispatch an incoming packet");
		found=netdev_get_by_name("ntest0");
		check(found==dev,"lookup an interface by name");
		if(found)netdev_put(found),found=NULL;
		check(netdev_snapshot(&info,1,&count,NULL)==0&&count==1&&
			info.ifindex==dev->ifindex&&info.stats.tx_packets==1&&
			info.stats.rx_packets==1,"snapshot interface state and counters");
		check(net_packet_handler_unregister(&handler)==0,
			"unregister a receive protocol");
		check(netdev_unregister(dev)==0&&state->stopped==1,
			"unregister and stop an interface");
		check(netdev_get_by_name("ntest0")==NULL,
			"an unregistered interface is no longer visible");
	}
	if(duplicate)netdev_put(duplicate);
	if(dev)netdev_put(dev);

	check(socket_family_register(&socket_test_family)==0,
		"register a socket family");
	check(socket_create_file(
		SOCKET_TEST_FAMILY,SOCK_STREAM|SOCK_NONBLOCK,7,&single
	)==0,
		"create an anonymous socket file");
	if(single){
		sock=socket_from_file(single);
		option=(socket_buffer){
			.address=(uintn_t)&option_value,.length=sizeof(option_value),
		};
		option_length=sizeof(option_value);
		check(single->type==FILE_SOCKET&&S_ISSOCK(file_get_mode(single)),
			"identify socket files with S_IFSOCK");
		check(has_bit(single->flags,FILE_NONBLOCK),
			"preserve SOCK_NONBLOCK on the open description");
		check(socket_getsockopt(
			sock,SOL_SOCKET,SO_PROTOCOL,&option,&option_length
		)==0&&option_value==7&&option_length==sizeof(option_value),
			"serve protocol-independent socket options");
		check(socket_bind(sock,&(socket_address){0})==EOPNOTSUPP,
			"report a missing protocol operation");
		check(socket_family_unregister(&socket_test_family)==EBUSY,
			"keep a family registered while sockets use it");
		file_unref(single),single=NULL;
	}
	check(socket_pair_files(
		SOCKET_TEST_FAMILY,SOCK_STREAM|SOCK_CLOEXEC,0,&first,&second
	)==0,"create a protocol socket pair");
	if(first&&second){
		size_t written=0,read=0;
		check(file_write(first,payload,sizeof(payload),&written)==0&&
			written==sizeof(payload),"route file write through sendmsg");
		check(file_read(second,output,sizeof(output),&read)==0&&
			read==sizeof(payload)&&!memcmp(output,payload,sizeof(payload)),
			"route file read through recvmsg");
	}
	if(first)file_unref(first);
	if(second)file_unref(second);
	check(socket_family_unregister(&socket_test_family)==0,
		"unregister an unused socket family");
	check(socket_create_file(
		SOCKET_TEST_FAMILY,SOCK_STREAM,0,&single
	)==EAFNOSUPPORT,
		"refuse a socket family that is not registered");
	if(single)file_unref(single);

	/* The built-in loopback must provide a usable IPv4/ICMP path. */
	loop=netdev_get_by_name("lo");
	check(loop!=NULL,"register the loopback interface");
	if(loop){
		net_device_info loop_info;
		ipv4_address_info loop_address;
		check(netdev_get_info(loop,&loop_info)==0&&
			has_bit(loop_info.flags,NETDEV_F_UP)&&
			has_bit(loop_info.flags,NETDEV_F_LOOPBACK),
			"bring loopback up");
		check(ipv4_address_get(loop,&loop_address)==0&&
			loop_address.address==htonl(INADDR_LOOPBACK)&&
			loop_address.netmask==htonl(0xff000000U),
			"configure loopback IPv4 address");
	}
	check(socket_create_file(
		AF_INET,SOCK_RAW|SOCK_NONBLOCK,IPPROTO_ICMP,&icmp_file
	)==0,"create a loopback ICMP socket");
	if(icmp_file){
		struct icmphdr echo={
			.type=ICMP_ECHO,.code=0,
			.un.echo={.id=htons(0x4e54),.sequence=htons(1)},
		};
		struct sockaddr_in destination_in={
			.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)},
		};
		socket_address destination={.length=sizeof(destination_in)};
		size_t sent=0,received=0;
		memcpy(destination.data,&destination_in,sizeof(destination_in));
		echo.checksum=internet_checksum(&echo,sizeof(echo));
		check(socket_connect(socket_from_file(icmp_file),&destination,0)==0,
			"connect the loopback ICMP socket");
		check(file_write(icmp_file,&echo,sizeof(echo),&sent)==0&&
			sent==sizeof(echo),"send an ICMP echo request on loopback");
		memzero(output,sizeof(output));
		check(file_read(icmp_file,output,sizeof(output),&received)==0&&
			received>=sizeof(struct iphdr)+sizeof(struct icmphdr)&&
			((struct iphdr*)output)->daddr==htonl(INADDR_LOOPBACK),
			"receive the loopback ICMP request");
		memzero(output,sizeof(output));
		received=0;
		check(file_read(icmp_file,output,sizeof(output),&received)==0&&
			received>=sizeof(struct iphdr)+sizeof(struct icmphdr)&&
			((struct icmphdr*)(output+sizeof(struct iphdr)))->type==ICMP_ECHOREPLY,
			"receive the loopback ICMP reply");
		if(loop){
			struct{
				struct iphdr ip;
				struct icmphdr icmp;
			}packet={0};
			net_device_info before,after;
			packet.ip.version=IPVERSION,packet.ip.ihl=sizeof(packet.ip)/4;
			packet.ip.tot_len=htons(sizeof(packet));
			packet.ip.ttl=IPDEFTTL,packet.ip.protocol=IPPROTO_ICMP;
			packet.ip.saddr=packet.ip.daddr=htonl(INADDR_LOOPBACK);
			packet.icmp.type=ICMP_ECHOREPLY;
			packet.icmp.un.echo.id=htons(0x4e54);
			packet.icmp.un.echo.sequence=htons(2);
			packet.icmp.checksum=internet_checksum(&packet.icmp,sizeof(packet.icmp));
			packet.ip.check=internet_checksum(&packet.ip,sizeof(packet.ip));
			check(netdev_get_info(loop,&before)==0&&
				netdev_xmit(loop,&packet,sizeof(packet))==0&&
				netdev_get_info(loop,&after)==0&&
				after.stats.tx_packets==before.stats.tx_packets+1&&
				after.stats.rx_packets==before.stats.rx_packets+1,
				"transmit through the loopback device");
			memzero(output,sizeof(output)),received=0;
			check(file_read(icmp_file,output,sizeof(output),&received)==0&&
				received==sizeof(packet),
				"deliver a packet sent through the loopback device");
		}
		file_unref(icmp_file),icmp_file=NULL;
	}
	if(loop)netdev_put(loop),loop=NULL;
	#undef check
	return failed?EIO:0;
}

static void network_selftest_autorun(void){
	int r;
	if(cmdline_lookup("driver_selftest")<0)return;
	r=network_selftest();
	if(r)log_error("FAIL: network framework self test: %s",strerror(r));
	else log_info("network framework self test passed");
}
KERNEL_CONSTRUCTOR(network_selftest_autorun);
