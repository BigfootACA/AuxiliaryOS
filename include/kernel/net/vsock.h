/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_NET_VSOCK_H
#define _KERNEL_NET_VSOCK_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<vm_sockets.h>
#include<kernel/net/socket.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct vsock_transport_ops vsock_transport_ops;
typedef struct vsock_transport_endpoint vsock_transport_endpoint;

#define VSOCK_TRANSPORT_OP_INVALID 0U
#define VSOCK_TRANSPORT_OP_REQUEST 1U
#define VSOCK_TRANSPORT_OP_RESPONSE 2U
#define VSOCK_TRANSPORT_OP_RST 3U
#define VSOCK_TRANSPORT_OP_SHUTDOWN 4U
#define VSOCK_TRANSPORT_OP_RW 5U
#define VSOCK_TRANSPORT_OP_CREDIT_UPDATE 6U
#define VSOCK_TRANSPORT_OP_CREDIT_REQUEST 7U
#define VSOCK_TRANSPORT_SHUTDOWN_RCV 1U
#define VSOCK_TRANSPORT_SHUTDOWN_SEND 2U
#define VSOCK_TRANSPORT_SEQ_EOM 1U
#define VSOCK_TRANSPORT_SEQ_EOR 2U

struct vsock_transport_ops{
	const char*name;
	uint32_t(*get_local_cid)(void);
	int(*connect)(vsock_transport_endpoint*endpoint);
	int(*accept)(vsock_transport_endpoint*endpoint);
	int(*reserve)(size_t frames);
	void(*release)(size_t frames);
	int(*send)(
		vsock_transport_endpoint*endpoint,const void*data,size_t length,
		uint32_t flags,bool reserved
	);
	int(*credit)(vsock_transport_endpoint*endpoint,uint32_t fwd_count);
	int(*cancel)(vsock_transport_endpoint*endpoint);
	int(*unsent_bytes)(vsock_transport_endpoint*endpoint,size_t*out);
	bool(*writable)(void);
	int(*shutdown)(vsock_transport_endpoint*endpoint,int how);
	/* Protocol closure is independent of endpoint destruction. */
	void(*close)(vsock_transport_endpoint*endpoint);
	uint32_t max_payload;
};

extern int vsock_transport_register(const vsock_transport_ops*ops);
extern int vsock_transport_unregister(const vsock_transport_ops*ops);
extern int vsock_transport_reset(const vsock_transport_ops*ops,int error);
extern uint32_t vsock_transport_local_cid(void);
extern const char*vsock_transport_name(void);
extern bool vsock_transport_online(void);
extern uint32_t vsock_transport_max_payload(void);
extern void vsock_ipcbus_notify(void);
extern const sockaddr_vm*vsock_transport_local(
	const vsock_transport_endpoint*endpoint
);
extern const sockaddr_vm*vsock_transport_peer(
	const vsock_transport_endpoint*endpoint
);
extern uint16_t vsock_transport_type(
	const vsock_transport_endpoint*endpoint
);
extern uint32_t vsock_transport_buffer_size(
	vsock_transport_endpoint*endpoint
);
extern int vsock_transport_credit_state(
	vsock_transport_endpoint*endpoint,uint32_t*buf_alloc,uint32_t*fwd_count
);
extern void*vsock_transport_private(vsock_transport_endpoint*endpoint);
extern socket*vsock_transport_socket(vsock_transport_endpoint*endpoint);
/* The calling transport sends any reset response required by a receive error. */
extern int vsock_transport_rx(
	uint64_t src_cid,uint32_t src_port,uint64_t dst_cid,uint32_t dst_port,
	uint16_t type,uint16_t op,uint32_t flags,uint32_t buf_alloc,
	uint32_t fwd_count,const void*data,size_t length
);
extern int vsock_transport_set_connected(
	vsock_transport_endpoint*endpoint,int error
);
extern int vsock_transport_set_shutdown(
	vsock_transport_endpoint*endpoint,int how
);
extern int vsock_transport_forward(
	vsock_transport_endpoint*endpoint,size_t length
);
/* Task context only: its locks are held elsewhere with interrupts enabled. */
extern void vsock_transport_tx_complete(const vsock_transport_ops*ops);
#ifdef CONFIG_SELFTEST
extern unsigned vsock_test_tx_complete_count(void);
/* Runs fn as an interrupt arriving while the transport list is locked would. */
extern void vsock_test_transport_locked(void(*fn)(void*arg),void*arg);
#endif

#ifdef __cplusplus
}
#endif
#endif
