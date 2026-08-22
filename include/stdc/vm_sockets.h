/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */

#ifndef _VM_SOCKETS_H
#define _VM_SOCKETS_H

#include<sys/socket.h>
#include<sys/ioctl.h>

#define VMADDR_CID_ANY 0xffffffffU
#define VMADDR_PORT_ANY 0xffffffffU
#define VMADDR_CID_HYPERVISOR 0U
#define VMADDR_CID_LOCAL 1U
#define VMADDR_CID_HOST 2U
#define VMADDR_FLAG_TO_HOST 0x01U

#define SOL_VSOCK 287
#define VSOCK_RECVERR 1

typedef struct sockaddr_vm{
	sa_family_t svm_family;
	uint16_t svm_reserved1;
	uint32_t svm_port;
	uint32_t svm_cid;
	uint8_t svm_flags;
	uint8_t svm_zero[sizeof(struct sockaddr)-
		sizeof(sa_family_t)-sizeof(uint16_t)-
		sizeof(uint32_t)-sizeof(uint32_t)-sizeof(uint8_t)];
}sockaddr_vm;

#define IOCTL_VM_SOCKETS_GET_LOCAL_CID _IO(7,0xb9)

#define SO_VM_SOCKETS_BUFFER_SIZE 0
#define SO_VM_SOCKETS_BUFFER_MIN_SIZE 1
#define SO_VM_SOCKETS_BUFFER_MAX_SIZE 2
#define SO_VM_SOCKETS_PEER_HOST_VM_ID 3
#define SO_VM_SOCKETS_TRUSTED 5
#define SO_VM_SOCKETS_CONNECT_TIMEOUT_OLD 6
#define SO_VM_SOCKETS_NONBLOCK_TXRX 7
#define SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW 8

#if __SIZEOF_LONG__==8
#define SO_VM_SOCKETS_CONNECT_TIMEOUT SO_VM_SOCKETS_CONNECT_TIMEOUT_OLD
#else
#define SO_VM_SOCKETS_CONNECT_TIMEOUT SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW
#endif

#endif
