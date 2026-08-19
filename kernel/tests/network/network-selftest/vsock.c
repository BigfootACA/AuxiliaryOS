/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * AF_VSOCK local endpoint self-test.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<sys/socket.h>
#include<vm_sockets.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/socket.h>
#include"network-selftest-private.h"

int network_selftest_vsock(void){
	struct sockaddr_vm bind_address={
		.svm_family=AF_VSOCK,
		.svm_cid=VMADDR_CID_ANY,
		.svm_port=VMADDR_PORT_ANY,
	};
	struct sockaddr_vm listener_address,peer_address;
	socket_address address={.length=sizeof(bind_address)};
	socket_address local={0},peer={0};
	file*listener=NULL,*client=NULL,*accepted=NULL;
	uint8_t output[sizeof("vsock")-1U]={0};
	static const uint8_t payload[]="vsock";
	size_t transferred=0;
	int failed=0;
	#define check(_condition,_message) NETWORK_SELFTEST_CHECK(failed,_condition,_message)
	memcpy(address.data,&bind_address,sizeof(bind_address));
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&listener)==0,
		"create AF_VSOCK listener"
	);
	if(listener){
		check(
			socket_bind(socket_from_file(listener),&address)==0&&
			socket_getname(socket_from_file(listener),&local,false)==0&&
			local.length==sizeof(listener_address),
			"bind a local CID_ANY and report the assigned address"
		);
		if(local.length==sizeof(listener_address)){
			memcpy(&listener_address,local.data,sizeof(listener_address));
			check(
				listener_address.svm_cid==VMADDR_CID_LOCAL&&
				listener_address.svm_port!=VMADDR_PORT_ANY,
				"assign a local CID and ephemeral port"
			);
		}
		check(
			socket_listen(socket_from_file(listener),4)==0,
			"listen on a local AF_VSOCK endpoint"
		);
	}
	if(listener){
		struct sockaddr_vm connect_address={
			.svm_family=AF_VSOCK,
			.svm_cid=VMADDR_CID_LOCAL,
			.svm_port=listener_address.svm_port,
		};
		address=(socket_address){.length=sizeof(connect_address)};
		memcpy(address.data,&connect_address,sizeof(connect_address));
		check(
			socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&client)==0&&
			socket_connect(socket_from_file(client),&address,SOCK_NONBLOCK)==0,
			"connect a local AF_VSOCK client"
		);
	}
	if(listener&&client){
		check(
			socket_accept(socket_from_file(listener),SOCK_NONBLOCK,&peer,&accepted)==0&&
			accepted!=NULL,
			"accept a local AF_VSOCK connection"
		);
	}
	if(client&&accepted){
		check(
			file_write(client,payload,sizeof(payload)-1U,&transferred)==0&&
			transferred==sizeof(payload)-1U&&
			file_read(accepted,output,sizeof(output),&transferred)==0&&
			transferred==sizeof(output)&&!memcmp(output,payload,sizeof(output)),
			"transfer data through a local AF_VSOCK stream"
		);
		check(
			socket_getname(socket_from_file(accepted),&peer,true)==0&&
			peer.length==sizeof(peer_address),
			"report the connected peer address"
		);
		if(peer.length==sizeof(peer_address)){
			memcpy(&peer_address,peer.data,sizeof(peer_address));
			check(
				peer_address.svm_family==AF_VSOCK&&
				peer_address.svm_cid==VMADDR_CID_LOCAL,
				"preserve the peer CID"
			);
		}
	}
	if(accepted)file_unref(accepted);
	if(client)file_unref(client);
	if(listener)file_unref(listener);
	#undef check
	return failed?EIO:0;
}
