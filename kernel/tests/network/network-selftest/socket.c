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
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<netinet/udp.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/inet.h>
#include<kernel/net/socket.h>
#include<kernel/net/udp.h>
#include"network-selftest-private.h"

#define SOCKET_TEST_FAMILY AF_ALG

typedef struct socket_test_state{
	struct socket_test_state*peer;
	uint8_t data[64];
	size_t length;
}socket_test_state;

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
	.family=SOCKET_TEST_FAMILY,
	.create=socket_test_create,
};

int network_selftest_socket(void){
	static const char payload[]="socket framework";
	static const inet_transport_error_info transport_error={.error=ECONNREFUSED};
	inet_flow transport_flow={0};
	file*first=NULL,*second=NULL,*single=NULL;
	socket_buffer option;
	socklen_t option_length;
	char output[64]={0};
	int option_value=0;
	int failed=0;
	socket*sock;
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	transport_flow.local.address.family=AF_INET;
	transport_flow.local.address.addr.v4=htonl(INADDR_LOOPBACK);
	transport_flow.local.port=htons(40000);
	transport_flow.remote.address=transport_flow.local.address;
	transport_flow.remote.port=htons(40001);

	check(socket_family_register(&socket_test_family)==0,"register a socket family");
	check(
		socket_create_file(SOCKET_TEST_FAMILY,SOCK_STREAM|SOCK_NONBLOCK,7,&single)==0,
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
		socket_pair_files(SOCKET_TEST_FAMILY,SOCK_STREAM|SOCK_CLOEXEC,0,&first,&second)==0,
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
		socket_create_file(SOCKET_TEST_FAMILY,SOCK_STREAM,0,&single)==EAFNOSUPPORT,
		"refuse a socket family that is not registered"
	);
	if(single)file_unref(single);
	check(
		inet_transport_error(IPPROTO_UDP,&transport_flow,&transport_error)==0,
		"validate a legal IPv4 transport error flow"
	);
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
