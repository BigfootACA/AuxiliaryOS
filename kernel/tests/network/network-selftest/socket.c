/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Socket framework self-tests.
 */

#define TAG "network-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/ip.h>
#include<netinet/udp.h>
#include<net/route.h>
#include<linux/if_ether.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/socket.h>
#include<kernel/net/udp.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/soc/cpu.h>
#include<kernel/tests/selftest.h>
#include"network-selftest-private.h"

typedef struct socket_test_state{
	struct socket_test_state*peer;
	uint8_t data[64];
	size_t length;
}socket_test_state;

#define SOCKET_TEST_TRANSPORT_PROTOCOL 253

static int socket_test_transport_unregister_result;
static inet_transport_protocol socket_test_transport;

static int socket_test_transport_create(socket*sock,int protocol){
	(void)sock;
	(void)protocol;
	return EPROTONOSUPPORT;
}

static int socket_test_transport_receive(
	const inet_packet_info*info,const void*payload,size_t length
){
	(void)info;
	(void)payload;
	(void)length;
	socket_test_transport_unregister_result=inet_transport_unregister(
		&socket_test_transport
	);
	return 0;
}

static inet_transport_protocol socket_test_transport={
	.type=SOCK_SEQPACKET,
	.protocol=SOCKET_TEST_TRANSPORT_PROTOCOL,
	.create=socket_test_transport_create,
	.receive=socket_test_transport_receive,
};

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

static int socket_test_send(socket*sock,socket_message*message,size_t*sent){
	socket_test_state*state=sock?sock->private:NULL;
	socket_test_state*peer=state?state->peer:NULL;
	if(sent)*sent=0;
	if(!peer)return ENOTCONN;
	if(message->length>sizeof(peer->data))return EMSGSIZE;
	if(socket_message_read(message,0,peer->data,message->length)!=0)return EFAULT;
	peer->length=message->length;
	if(sent)*sent=message->length;
	return 0;
}

static int socket_test_recv(socket*sock,socket_message*message,size_t*received){
	socket_test_state*state=sock?sock->private:NULL;
	size_t take;
	if(received)*received=0;
	if(!state)return EINVAL;
	take=MIN(state->length,message->length);
	if(socket_message_write(message,0,state->data,take)!=0)return EFAULT;
	if(take<state->length)memmove(state->data,state->data+take,state->length-take);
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
	sock->private=zalloc(sizeof(socket_test_state));
	if(!sock->private)return ENOMEM;
	sock->ops=&socket_test_ops;
	return 0;
}

static socket_family socket_test_family={
	.create=socket_test_create,
};

typedef struct udp_error_race{
	socket*sock;
	inet_flow flow;
	unsigned rounds;
	unsigned polls;
	unsigned errors;
	unsigned published;
	int result;
	volatile unsigned ready;
	volatile unsigned poll_calls;
	volatile unsigned error_calls;
	volatile bool max_concurrent;
	volatile bool poll_ready;
	volatile bool go;
	volatile bool abort;
}udp_error_race;

static void udp_error_race_ready(udp_error_race*race){
	__atomic_add_fetch(&race->ready,1,__ATOMIC_RELEASE);
	while(
		!__atomic_load_n(&race->go,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&race->abort,__ATOMIC_ACQUIRE)
	)task_yield();
}

static int udp_poll_race_worker(void*arg){
	udp_error_race*race=arg;
	udp_error_race_ready(race);
	if(__atomic_load_n(&race->abort,__ATOMIC_ACQUIRE))return 0;
	while(
		!__atomic_load_n(&race->published,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&race->abort,__ATOMIC_ACQUIRE)
	)
		task_yield();
	if(__atomic_load_n(&race->abort,__ATOMIC_ACQUIRE))return 0;
	__atomic_store_n(&race->poll_ready,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<race->rounds;i++){
		__atomic_add_fetch(
			&race->poll_calls,1,__ATOMIC_ACQ_REL
		);
		if(__atomic_load_n(
			&race->error_calls,__ATOMIC_ACQUIRE
		))__atomic_store_n(
			&race->max_concurrent,true,__ATOMIC_RELEASE
		);
		if(race->sock->ops->poll(race->sock,NULL)&POLLERR)
			race->polls++;
		__atomic_sub_fetch(
			&race->poll_calls,1,__ATOMIC_ACQ_REL
		);
	}
	return 0;
}

static int udp_transport_error_race_worker(void*arg){
	udp_error_race*race=arg;
	inet_transport_error_info info={.error=EMSGSIZE};
	udp_error_race_ready(race);
	if(__atomic_load_n(&race->abort,__ATOMIC_ACQUIRE))return 0;
	for(unsigned i=0;i<race->rounds&&!race->result;i++){
		__atomic_add_fetch(
			&race->error_calls,1,__ATOMIC_ACQ_REL
		);
		if(__atomic_load_n(
			&race->poll_calls,__ATOMIC_ACQUIRE
		))__atomic_store_n(
			&race->max_concurrent,true,__ATOMIC_RELEASE
		);
		race->result=inet_transport_error(IPPROTO_UDP,&race->flow,&info);
		__atomic_sub_fetch(
			&race->error_calls,1,__ATOMIC_ACQ_REL
		);
		if(!race->result){
			race->errors++;
			__atomic_add_fetch(
				&race->published,1,__ATOMIC_RELEASE
			);
		}else __atomic_store_n(
			&race->abort,true,__ATOMIC_RELEASE
		);
		if(__atomic_load_n(&race->abort,__ATOMIC_ACQUIRE))break;
		if(!i)while(!__atomic_load_n(
			&race->poll_ready,__ATOMIC_ACQUIRE
		)&&!__atomic_load_n(
			&race->abort,__ATOMIC_ACQUIRE
		))task_yield();
	}
	return race->result;
}

static unsigned udp_error_race_cpus(int ids[2]){
	unsigned count=0;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(
			!processor||
			__atomic_load_n(
				&processor->status,__ATOMIC_ACQUIRE
			)!=CPU_RUNNING
		)continue;
		if(count<2)ids[count]=(int)processor->index;
		count++;
	}
	return count;
}

static int network_selftest_udp_multicast(void){
	static const uint8_t text[]="multicast";
	struct sockaddr_in bind_in={
		.sin_family=AF_INET,
		.sin_port=htons(40123),
	};
	struct ip_mreq request={
		.imr_multiaddr={.s_addr=htonl(0xef010101U)},
		.imr_interface = { .s_addr = htonl(INADDR_LOOPBACK) },
	};
	struct{
		struct iphdr ip;
		struct udphdr udp;
		uint8_t payload[sizeof(text)];
	}packet;
	inet_flow flow={0};
	net_device*loop=NULL;
	file*joined=NULL,*unjoined=NULL,*sender=NULL;
	ipv4_route_info multicast_route={0};
	socket_buffer option;
	int one=1,failed=0;
	bool multicast_route_added=false;
	size_t received=0;
	uint8_t output[sizeof(text)+4]={0};
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	loop=netdev_get_by_name("lo");
	check(loop!=NULL,"find loopback for UDP multicast");
	check(
		socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&joined)==0&&
		socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&unjoined)==0,
		"create UDP multicast sockets"
	);
	if(joined&&unjoined){
		socket_address address={.length=sizeof(bind_in)};
		option=(socket_buffer){
			.address=(uintn_t)&one,
			.length=sizeof(one),
		};
		{
			int invalid_ifindex=INT_MAX,reported_ifindex=0;
			socklen_t reported_length=sizeof(reported_ifindex);
			socket_buffer ifindex_option={
				.address=(uintn_t)&invalid_ifindex,
				.length=sizeof(invalid_ifindex),
			};
			check(
				socket_setsockopt(
					socket_from_file(joined),SOL_SOCKET,SO_BINDTOIFINDEX,
					&ifindex_option
				)==0,
				"store a socket interface index before the device exists"
			);
			ifindex_option.address=(uintn_t)&reported_ifindex;
			check(
				socket_getsockopt(
					socket_from_file(joined),SOL_SOCKET,SO_BINDTOIFINDEX,
					&ifindex_option,&reported_length
				)==0&&reported_ifindex==invalid_ifindex&&
				reported_length==sizeof(reported_ifindex),
				"report a stored socket interface index"
			);
			reported_ifindex=0;
			check(
				socket_setsockopt(
					socket_from_file(joined),SOL_SOCKET,SO_BINDTOIFINDEX,
					&ifindex_option
				)==0,
				"clear the socket interface index"
			);
		}
		memcpy(address.data,&bind_in,sizeof(bind_in));
		check(
			socket_setsockopt(
				socket_from_file(joined),SOL_SOCKET,SO_REUSEADDR,&option
			)==0&&socket_setsockopt(
				socket_from_file(unjoined),SOL_SOCKET,SO_REUSEADDR,&option
			)==0,
			"enable UDP multicast port reuse"
		);
		check(
			socket_bind(socket_from_file(joined),&address)==0&&
			socket_bind(socket_from_file(unjoined),&address)==0,
			"bind reusable UDP multicast sockets"
		);
		option=(socket_buffer){
			.address=(uintn_t)&request,
			.length=sizeof(request),
		};
		check(
			socket_setsockopt(
				socket_from_file(joined),SOL_IP,IP_ADD_MEMBERSHIP,&option
			)==0,
			"join an IPv4 multicast group"
		);
		check(
			socket_setsockopt(
				socket_from_file(joined),SOL_IP,IP_ADD_MEMBERSHIP,&option
			)==EADDRINUSE,
			"reject joining an IPv4 multicast group twice"
		);
		memzero(&packet,sizeof(packet));
		packet.ip.version=IPVERSION;
		packet.ip.ihl=sizeof(packet.ip)/4;
		packet.ip.tot_len=htons(sizeof(packet));
		packet.ip.ttl=1;
		packet.ip.protocol=IPPROTO_UDP;
		packet.ip.saddr=htonl(INADDR_LOOPBACK);
		packet.ip.daddr=request.imr_multiaddr.s_addr;
		packet.udp.source=htons(40124);
		packet.udp.dest=bind_in.sin_port;
		packet.udp.len=htons(sizeof(packet.udp)+sizeof(text));
		memcpy(packet.payload,text,sizeof(text));
		flow.local.port=packet.udp.source;
		flow.remote.port=packet.udp.dest;
		inet_address_set_ipv4(&flow.local.address,packet.ip.saddr);
		inet_address_set_ipv4(&flow.remote.address,packet.ip.daddr);
		packet.udp.check=0;
		check(
			inet_flow_checksum(
				&flow,IPPROTO_UDP,&packet.udp,
				sizeof(packet.udp)+sizeof(text),&packet.udp.check
			)==0,
			"calculate a multicast UDP checksum"
		);
		packet.ip.check=internet_checksum(&packet.ip,sizeof(packet.ip));
		check(
			netdev_receive(loop,ETH_P_IP,&packet,sizeof(packet))==0,
			"deliver an IPv4 multicast packet"
		);
		check(
			file_read(unjoined,output,sizeof(output),&received)==EAGAIN,
			"reject multicast on a socket without membership"
		);
		received=0;
		check(
			file_read(joined,output,sizeof(output),&received)==0&&
			received==sizeof(text)&&!memcmp(output,text,sizeof(text)),
			"deliver multicast only to the joined socket"
		);
		check(
			socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&sender)==0,
			"create a multicast sender"
		);
		if(sender){
			struct sockaddr_in send_in={
				.sin_family=AF_INET,
				.sin_port=bind_in.sin_port,
				.sin_addr=request.imr_multiaddr,
			};
			socket_address send_address={.length=sizeof(send_in)};
			socket_iovec send_iov={
				.base=(uintn_t)text,
				.length=sizeof(text),
			};
			socket_message send_message={
				.iov=&send_iov,
				.iov_count=1,
				.length=sizeof(text),
				.name=send_address,
				.has_name=true,
				.flags=MSG_DONTWAIT|MSG_EOR|MSG_BATCH,
			};
			memcpy(send_message.name.data,&send_in,sizeof(send_in));
			multicast_route=(ipv4_route_info){
				.ifindex=loop->ifindex,
				.destination=request.imr_multiaddr.s_addr,
				.netmask=htonl(UINT32_MAX),
				.source=htonl(INADDR_LOOPBACK),
				.flags=RTF_UP,
			};
			check(
				(multicast_route_added=ipv4_route_add(&multicast_route)==0),
				"install a temporary loopback multicast route"
			);
			if(multicast_route_added){
				one=0;
				option=(socket_buffer){
					.address=(uintn_t)&one,
					.length=sizeof(one),
				};
				check(
					socket_setsockopt(
						socket_from_file(sender),SOL_IP,IP_MULTICAST_LOOP,&option
					)==0,
					"disable IPv4 multicast loopback"
				);
				received=0;
				check(
					socket_sendmsg(
						socket_from_file(sender),&send_message,&received
					)==0&&received==sizeof(text)&&
					file_read(joined,output,sizeof(output),&received)==EAGAIN,
					"suppress a multicast copy when loopback is disabled"
				);
				one=1;
				check(
					socket_setsockopt(
						socket_from_file(sender),SOL_IP,IP_MULTICAST_LOOP,&option
					)==0,
					"restore IPv4 multicast loopback"
				);
				received=0;
				check(
					socket_sendmsg(
						socket_from_file(sender),&send_message,&received
					)==0&&received==sizeof(text)&&
					file_read(joined,output,sizeof(output),&received)==0&&
					received==sizeof(text)&&!memcmp(output,text,sizeof(text)),
					"deliver a multicast copy when loopback is enabled"
				);
				check(
					ipv4_route_delete(&multicast_route)==0,
					"remove the temporary loopback multicast route"
				);
				multicast_route_added=false;
			}
		}
		option=(socket_buffer){
			.address=(uintn_t)&request,
			.length=sizeof(request),
		};
		check(
			socket_setsockopt(
				socket_from_file(joined),SOL_IP,IP_DROP_MEMBERSHIP,&option
			)==0,
			"leave an IPv4 multicast group"
		);
		check(
			socket_setsockopt(
				socket_from_file(joined),SOL_IP,IP_DROP_MEMBERSHIP,&option
			)==EADDRNOTAVAIL,
			"reject leaving a group twice"
		);
	}
	if(multicast_route_added)ipv4_route_delete(&multicast_route);
	if(sender)file_unref(sender);
	if(joined)file_unref(joined);
	if(unjoined)file_unref(unjoined);
	if(loop)netdev_put(loop);
	#undef check
	return failed?EIO:0;
}

int network_selftest_socket(void){
	static const char payload[]="socket framework";
	static const inet_transport_error_info transport_error={.error=ECONNREFUSED};
	inet_flow transport_flow={0};
	file*first=NULL,*second=NULL,*single=NULL,*raw=NULL;
	file*udp=NULL;
	socket_buffer option;
	socklen_t option_length;
	char output[64]={0};
	int option_value=0;
	int failed=0;
	int test_family=AF_MAX-1;
	socket*sock;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	check(
		socket_snapshot_remote_visible(false,1000,1000)&&
		!socket_snapshot_remote_visible(false,0,1000)&&
		!socket_snapshot_remote_visible(false,1000,0)&&
		socket_snapshot_remote_visible(true,0,1000),
		"hide remote endpoints from users that do not own the socket"
	);
	transport_flow.local.address.family=AF_INET;
	transport_flow.local.address.addr.v4=htonl(INADDR_LOOPBACK);
	transport_flow.local.port=htons(40000);
	transport_flow.remote.address=transport_flow.local.address;
	transport_flow.remote.port=htons(40001);

	while(test_family>0&&socket_family_find(test_family))test_family--;
	if(!test_family)return ENOSPC;
	socket_test_family.family=test_family;
	check(socket_family_register(&socket_test_family)==0,"register a socket family");
	check(
		socket_create_file(test_family,SOCK_STREAM|SOCK_NONBLOCK,7,&single)==0,
		"create an anonymous socket file"
	);
	if(single){
		sock=socket_from_file(single);
		option=(socket_buffer){
			.address=(uintn_t)&option_value,
			.length=sizeof(option_value),
		};
		option_length=sizeof(option_value);
		check(single->type==FILE_SOCKET&&S_ISSOCK(file_get_mode(single)),"identify socket files with S_IFSOCK");
		check(has_bit(single->flags,FILE_NONBLOCK),"preserve SOCK_NONBLOCK on the open description");
		check(
			socket_getsockopt(sock,SOL_SOCKET,SO_PROTOCOL,&option,&option_length)==0&&option_value==7&&option_length==sizeof(option_value),
			"serve protocol-independent socket options"
		);
		check(socket_bind(sock,&(socket_address){0})==EOPNOTSUPP,"report a missing protocol operation");
		check(socket_family_unregister(&socket_test_family)==EBUSY,"keep a family registered while sockets use it");
		file_unref(single),single=NULL;
	}
	check(
		socket_pair_files(test_family,SOCK_STREAM|SOCK_CLOEXEC,0,&first,&second)==0,
		"create a protocol socket pair"
	);
	if(first&&second){
		size_t written=0,read=0;
		check(file_write(first,payload,sizeof(payload),&written)==0&&written==sizeof(payload),"route file write through sendmsg");
		check(
			file_read(second,output,sizeof(output),&read)==0&&read==sizeof(payload)&&!memcmp(output,payload,sizeof(payload)),
			"route file read through recvmsg"
		);
	}
	if(first)file_unref(first);
	if(second)file_unref(second);
	check(socket_family_unregister(&socket_test_family)==0,"unregister an unused socket family");
	check(
		socket_create_file(test_family,SOCK_STREAM,0,&single)==EAFNOSUPPORT,
		"refuse a socket family that is not registered"
	);
	if(single)file_unref(single);
	check(
		socket_create_file(AF_INET,SOCK_RAW|SOCK_NONBLOCK,IPPROTO_UDP,&raw)==0,
		"create an IPv4 raw socket for route options"
	);
	if(raw){
		option_value=1;
		option=(socket_buffer){
			.address=(uintn_t)&option_value,
			.length=sizeof(option_value),
		};
		check(
			socket_setsockopt(
				socket_from_file(raw),SOL_SOCKET,SO_DONTROUTE,&option
			)==0,
			"set SO_DONTROUTE on an IPv4 raw socket"
		);
		option_value=0;
		option_length=sizeof(option_value);
		check(
			socket_getsockopt(
				socket_from_file(raw),SOL_SOCKET,SO_DONTROUTE,&option,
				&option_length
			)==0&&option_value==1&&option_length==sizeof(option_value),
			"read SO_DONTROUTE from an IPv4 raw socket"
		);
		option_value=0;
		check(
			socket_setsockopt(
				socket_from_file(raw),SOL_SOCKET,SO_DONTROUTE,&option
			)==0,
			"clear SO_DONTROUTE on an IPv4 raw socket"
		);
		file_unref(raw),raw=NULL;
	}
	check(
		inet_transport_error(IPPROTO_UDP,&transport_flow,&transport_error)==0,
		"validate a legal IPv4 transport error flow"
	);
	check(
		socket_create_file(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&udp)==0,
		"create a UDP socket for asynchronous error delivery"
	);
	if(udp){
		struct sockaddr_in local={
			.sin_family=AF_INET,
			.sin_port=transport_flow.local.port,
			.sin_addr={.s_addr=transport_flow.local.address.addr.v4},
		};
		struct sockaddr_in peer={
			.sin_family=AF_INET,
			.sin_port=transport_flow.remote.port,
			.sin_addr={.s_addr=transport_flow.remote.address.addr.v4},
		};
		socket_address local_address={.length=sizeof(local)};
		socket_address peer_address={.length=sizeof(peer)};
		uint8_t byte=0;
		socket_iovec iov={.base=(uintn_t)&byte,.length=sizeof(byte)};
		socket_message message={
			.iov=&iov,
			.iov_count=1,
			.length=sizeof(byte),
			.flags=MSG_DONTWAIT,
		};
		size_t received=0;
		memcpy(local_address.data,&local,sizeof(local));
		memcpy(peer_address.data,&peer,sizeof(peer));
		check(
			socket_bind(socket_from_file(udp),&local_address)==0&&
			socket_connect(socket_from_file(udp),&peer_address,0)==0,
			"bind and connect the UDP error socket"
		);
		{
			udp_error_race race={
				.sock=socket_from_file(udp),
				.flow=transport_flow,
				.rounds=16384,
			};
			task*poll_task=NULL,*error_task=NULL;
			bool poll_started=false,error_started=false;
			int cpu_ids[2]={0,1};
			bool two_cpus=udp_error_race_cpus(cpu_ids)>=2;
			bool bound=false;
			int code=0;
			poll_task=task_create_kernel_ex(
				"udp-poll-error-race",udp_poll_race_worker,
				&race,TASK_PRIORITY_DEFAULT,false
			);
			error_task=task_create_kernel_ex(
				"udp-publish-error-race",
				udp_transport_error_race_worker,
				&race,TASK_PRIORITY_DEFAULT,false
			);
			check(
				poll_task&&error_task,
				"create concurrent UDP poll and error tasks"
			);
			if(poll_task&&error_task){
				if(two_cpus)bound=
					task_bind_cpu(poll_task,cpu_ids[0])==0&&
					task_bind_cpu(error_task,cpu_ids[1])==0;
				poll_started=task_start(poll_task)==0;
				error_started=task_start(error_task)==0;
				check(
					poll_started&&error_started,
					"start concurrent UDP poll and error tasks"
				);
				if(!poll_started||!error_started)
					__atomic_store_n(
						&race.abort,true,__ATOMIC_RELEASE
					);
				if(poll_started&&error_started)
					selftest_wait_while(
						__atomic_load_n(
							&race.ready,
							__ATOMIC_ACQUIRE
						)!=2
					)task_msleep(1);
				__atomic_store_n(&race.go,true,__ATOMIC_RELEASE);
				if(error_started)
					selftest_task_join(error_task,&code);
				if(poll_started)
					selftest_task_join(poll_task,&code);
				if(!poll_started)task_free(poll_task);
				if(!error_started)task_free(error_task);
				if(
					two_cpus&&bound&&
					!__atomic_load_n(
						&race.max_concurrent,
						__ATOMIC_ACQUIRE
					)
				)log_warn(
					"UDP lock-order overlap not observed; "
					"concurrency coverage skipped"
				);
				check(
					poll_started&&error_started&&
					!__atomic_load_n(
						&race.abort,__ATOMIC_ACQUIRE
					)&&
					race.polls==race.rounds&&
					race.errors==race.rounds,
					"publish UDP errors without inverting socket locks"
				);
			}else{
				if(poll_task)task_free(poll_task);
				if(error_task)task_free(error_task);
			}
		}
		check(
			inet_transport_error(
				IPPROTO_UDP,&transport_flow,
				&(inet_transport_error_info){.error=EMSGSIZE}
			)==0&&
			socket_recvmsg(socket_from_file(udp),&message,&received)==EMSGSIZE,
			"return an asynchronous UDP error from the receive path"
		);
		file_unref(udp),udp=NULL;
	}
	check(
		network_selftest_udp_multicast()==0,
		"exercise UDP multicast membership filtering"
	);
	{
		inet_packet_info info={0};
		uint8_t payload=0;
		inet_address_set_ipv4(&info.source,htonl(0xc0000202U));
		inet_address_set_ipv4(&info.destination,htonl(0xc0000201U));
		socket_test_transport_unregister_result=0;
		check(
			inet_transport_register(&socket_test_transport)==0,
			"register a transport protocol"
		);
		check(
			inet_transport_register(&socket_test_transport)==EEXIST,
			"reject a duplicate transport registration"
		);
		check(
			inet_transport_receive(
				SOCKET_TEST_TRANSPORT_PROTOCOL,&info,&payload,0
			)==0&&socket_test_transport_unregister_result==EBUSY,
			"hold a transport reference while dispatching receive"
		);
		check(
			inet_transport_unregister(&socket_test_transport)==0,
			"unregister an idle transport protocol"
		);
		check(
			inet_transport_receive(
				SOCKET_TEST_TRANSPORT_PROTOCOL,&info,&payload,0
			)==ENOPROTOOPT,
			"reject receive after transport removal"
		);
	}
	{
		struct udphdr broadcast_header={
			.source=htons(40001),
			.dest=htons(40002),
			.len=htons(sizeof(broadcast_header)),
		};
		inet_packet_info broadcast_info={
			.ifindex=1,
			.hop_limit=64,
			.broadcast=true,
		};
		inet_address_set_ipv4(&broadcast_info.source,htonl(0xc0000202U));
		inet_address_set_ipv4(
			&broadcast_info.destination,htonl(INADDR_BROADCAST)
		);
		inet_address_set_ipv4(
			&broadcast_info.local_address,htonl(0xc0000201U)
		);
		check(
			udp_receive(&broadcast_info,&broadcast_header,sizeof(broadcast_header))==0,
			"discard a broadcast UDP packet without matching sockets"
		);
	}
	#undef check
	return failed?EIO:0;
}
