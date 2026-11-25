/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Protocol-independent socket core.
 */

#ifndef _KERNEL_SOCKET_H
#define _KERNEL_SOCKET_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<sys/socket.h>
#include<sys/types.h>
#include<kernel/core/iovec.h>
#include<kernel/core/spinlock.h>

#ifdef __cplusplus
extern "C"{
#endif

#define SOCKET_IOV_MAX 1024

typedef struct socket socket;
typedef struct socket_family socket_family;
typedef struct socket_operations socket_operations;
typedef struct socket_address socket_address;
typedef kernel_iovec socket_iovec;
typedef struct socket_buffer socket_buffer;
typedef struct socket_message socket_message;
struct file;
struct mm_struct;
struct poll_table;

typedef enum socket_state{
	SOCKET_FREE=0,
	SOCKET_UNCONNECTED,
	SOCKET_CONNECTING,
	SOCKET_CONNECTED,
	SOCKET_DISCONNECTING,
}socket_state;

struct socket_address{
	socklen_t length;
	uint8_t data[_SS_MAXSIZE];
};

/* A checked view of either userspace or kernel memory. */
struct socket_buffer{
	struct mm_struct*mm;
	uintn_t address;
	size_t length;
};

struct socket_message{
	struct mm_struct*mm;
	socket_iovec*iov;
	size_t iov_count;
	size_t length;
	socket_address name;
	bool has_name;
	socket_buffer control;
	size_t control_length;
	int flags;
	int result_flags;
};

struct socket_operations{
	int(*release)(socket*sock);
	int(*set_bound_ifindex)(socket*sock,uint32_t ifindex);
	int(*bind)(socket*sock,const socket_address*address);
	int(*connect)(socket*sock,const socket_address*address,int flags);
	int(*socketpair)(socket*first,socket*second);
	int(*listen)(socket*sock,int backlog);
	int(*accept)(socket*sock,socket*accepted,int flags,socket_address*peer);
	int(*getname)(socket*sock,socket_address*address,bool peer);
	int(*sendmsg)(socket*sock,socket_message*message,size_t*sent);
	int(*recvmsg)(socket*sock,socket_message*message,size_t*received);
	int(*setsockopt)(
		socket*sock,int level,int option,const socket_buffer*value
	);
	int(*getsockopt)(
		socket*sock,int level,int option,socket_buffer*value,socklen_t*length
	);
	int(*shutdown)(socket*sock,int how);
	int(*ioctl)(
		socket*sock,uint64_t action,uint64_t value,
		struct mm_struct*mm,intn_t*result
	);
	uint32_t(*poll)(socket*sock,struct poll_table*table);
	void(*file_ref_changed)(void);
};

struct socket_family{
	int family;
	int(*create)(socket*sock,int protocol);
	socket_family*next;
	unsigned active;
	bool registered;
};

struct net;

struct socket{
	spinlock lock;
	void *security;
	struct net*net;
	socket_family*family;
	const socket_operations*ops;
	struct file*file;
	void*private;
	int domain;
	int type;
	int protocol;
	int error;
	/* Generic SO_BINDTODEVICE/SO_BINDTOIFINDEX state. */
	uint32_t bound_ifindex;
	/* Generic Linux socket-level options. */
	uint32_t priority;
	size_t receive_lowat;
	/* Zero disables the Linux SO_RCVTIMEO/SO_SNDTIMEO deadlines. */
	uint64_t receive_timeout_ms;
	uint64_t send_timeout_ms;
	/* Generic Linux SO_LINGER state, consumed by stream protocols on release. */
	uint64_t linger_ms;
	pid_t creator_pid;
	uid_t creator_uid;
	socket_state state;
	bool accepting;
	bool oob_inline;
	bool linger_on;
};

extern int socket_family_register(socket_family*family);
extern int socket_family_unregister(socket_family*family);
extern socket_family*socket_family_find(int family);
extern int socket_create_file(int domain,int type,int protocol,struct file**out);
extern int socket_pair_files(
	int domain,int type,int protocol,struct file**first,struct file**second
);
extern socket*socket_from_file(struct file*file);
extern bool socket_bind_port_allowed(socket*sock,uint16_t port);
extern int socket_bind(socket*sock,const socket_address*address);
extern int socket_connect(socket*sock,const socket_address*address,int flags);
extern int socket_listen(socket*sock,int backlog);
extern int socket_accept(
	socket*sock,int flags,socket_address*peer,struct file**accepted
);
extern int socket_getname(socket*sock,socket_address*address,bool peer);
extern int socket_sendmsg(socket*sock,socket_message*message,size_t*sent);
extern int socket_recvmsg(socket*sock,socket_message*message,size_t*received);
extern int socket_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
);
extern int socket_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
);
extern int socket_shutdown(socket*sock,int how);
extern uint64_t socket_receive_timeout_ms(socket*sock);
extern uint64_t socket_send_timeout_ms(socket*sock);
extern int socket_buffer_read(
	const socket_buffer*buffer,size_t offset,void*out,size_t length
);
extern int socket_buffer_write(
	const socket_buffer*buffer,size_t offset,const void*data,size_t length
);
extern int socket_message_read(
	const socket_message*message,size_t offset,void*out,size_t length
);
extern int socket_message_write(
	const socket_message*message,size_t offset,const void*data,size_t length
);

/*
 * A socket snapshot exposes a remote endpoint only to the user that owns
 * the socket, unless the request explicitly asks for process data.
 */
static inline bool socket_snapshot_remote_visible(
	bool processes,uid_t owner,uid_t caller
){
	return processes||owner==caller;
}

/* The caller includes sections.h/initdata.h before using this macro. */
#if defined(KERNEL_CONSTRUCTOR)
#define REGISTER_SOCKET_FAMILY(_family) \
	static void register_socket_family_##_family(void){ \
		(void)socket_family_register(&(_family)); \
	} \
	KERNEL_CONSTRUCTOR(register_socket_family_##_family)
#endif

#ifdef __cplusplus
}
#endif
#endif
