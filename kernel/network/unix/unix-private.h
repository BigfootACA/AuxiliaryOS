/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_NETWORK_UNIX_PRIVATE_H
#define KERNEL_NETWORK_UNIX_PRIVATE_H

#define TAG "unix"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<list.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/atomic.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/poll.h>
#include<kernel/task/sync.h>
#include<kernel/task/signal.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/security/subject.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/socket.h>

#define UNIX_BUFFER_SIZE         (64U*1024U)
#define UNIX_STREAM_CHUNK        4096U
#define UNIX_BACKLOG_MAX         128U
#define UNIX_RIGHTS_INFLIGHT_MAX (FD_MAX*16U)
#define UNIX_RIGHTS_USERS_MAX    64U
#define UNIX_RIGHTS_CHARGE       256U

typedef struct unix_endpoint unix_endpoint;
typedef struct unix_packet unix_packet;
typedef struct unix_rights_edge unix_rights_edge;

typedef struct unix_name{
	socket_address address;
	bool abstract;
	char path[UNIX_PATH_MAX+1];
}unix_name;

struct unix_packet{
	list node;
	size_t length;
	size_t offset;
	size_t charge;
	file**files;
	size_t file_count;
	unix_rights_edge*edges;
	size_t edge_count;
	struct ucred credentials;
	socket_address source;
	uid_t rights_owner;
	bool control_consumed;
	bool edges_linked;
	uint8_t data[];
};

struct unix_rights_edge{
	unix_rights_edge*next;
	unix_endpoint*from;
	unix_endpoint*to;
	file*fo;
};

struct unix_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex receive_lock;
	wait_queue read_wait;
	wait_queue write_wait;
	wait_queue accept_wait;
	list_queue receive;
	list_queue pending;
	list pending_node;
	unix_endpoint*registry_next;
	unix_endpoint*peer;
	unix_endpoint*listener;
	file*bound_node;
	socket_address local;
	socket_address peer_name;
	struct ucred owner_credentials;
	struct ucred peer_credentials;
	struct security_identity security,peer_security;
	size_t queued_bytes;
	size_t rights_inflight;
	uint64_t rights_gc_live;
	uint64_t rights_gc_locked;
	uint64_t rights_gc_queue_locked;
	uint64_t rights_gc_done;
	unsigned backlog;
	int type;
	bool abstract;
	bool in_registry;
	bool bound;
	bool listening;
	bool connecting;
	bool closed;
	bool read_shutdown;
	bool write_shutdown;
	bool peer_write_closed;
	bool peer_closed;
	bool passcred;
	bool has_peer_credentials;
};

extern const socket_operations unix_operations;
extern spinlock unix_global_lock;
extern unix_endpoint*unix_registry;
extern unix_rights_edge*unix_rights_edges;
extern size_t unix_rights_inflight;
extern uint64_t unix_rights_generation;
extern bool unix_rights_gc_pending;
extern wait_queue unix_rights_gc_wait;

extern struct ucred unix_current_credentials(void);
// whether the current task may send SCM_CREDENTIALS saying c
extern bool unix_credentials_claimable(const struct ucred*c);
extern void unix_address_unnamed(socket_address*address);
extern int unix_address_parse(
	const socket_address*address,bool allow_unspec,unix_name*name
);
extern unix_endpoint*unix_get(unix_endpoint*endpoint);
extern void unix_rights_schedule_locked(void);
extern void unix_rights_schedule(void);
extern void unix_rights_link_locked(
	unix_packet*packet,unix_endpoint*destination
);
extern void unix_rights_unlink_locked(unix_packet*packet);
extern void unix_rights_unlink(unix_packet*packet);
extern int unix_rights_account(file*fo);
extern int unix_rights_account_owner(file *fo, uid_t owner);
extern void unix_rights_drop(file*fo);
extern void unix_rights_drop_owner(file *fo, uid_t owner);
extern void unix_packet_free(unix_packet*packet);

extern void unix_endpoint_put(unix_endpoint*endpoint);
extern void*unix_poll_owner_get(void*owner);
extern void unix_poll_owner_put(void*owner);
extern unix_endpoint*unix_endpoint_new(int type);
extern int unix_path_create(const char*path,file**out);
extern int unix_registry_add(
	unix_endpoint*endpoint,const unix_name*name,file*node
);
extern void unix_registry_remove(unix_endpoint*endpoint);
extern unix_endpoint*unix_registry_lookup(const unix_name*name,int*error);
extern unix_endpoint*unix_peer_get(unix_endpoint*endpoint);
extern int unix_peer_link_locked(
	unix_endpoint*first,unix_endpoint*second,bool credentials
);
extern void unix_peer_link_notify(
	unix_endpoint*first,unix_endpoint*second,bool connected
);
extern int unix_peer_link(
	unix_endpoint*first,unix_endpoint*second,bool credentials
);
extern void unix_peer_replace(
	unix_endpoint*endpoint,unix_endpoint*replacement
);
extern void unix_peer_notify_closed(unix_endpoint*peer,bool closed);
extern void unix_peer_disconnect(unix_endpoint*endpoint);
extern void unix_endpoint_close(unix_endpoint*endpoint);
extern void unix_file_array_free(file **files, size_t count, uid_t owner);
extern int unix_control_import(
	const socket_message*message,file***files_out,size_t*count_out
);
extern int unix_control_emit(unix_endpoint*receiver,socket_message*message,const unix_packet*packet);
extern int unix_control_check(const unix_packet*packet);
extern int unix_packet_charge(
	file*const*files,size_t file_count,size_t length,size_t*charge_out
);
extern unix_packet *unix_packet_new(
	unix_endpoint *source, const socket_message *message,
	size_t offset, size_t length, file **files, size_t file_count,
	uid_t rights_owner
);

extern int unix_sendmsg(socket*sock,socket_message*message,size_t*sent);
extern int unix_recvmsg(socket*sock,socket_message*message,size_t*received);
extern uint32_t unix_poll(socket*sock,poll_table*table);

#endif
