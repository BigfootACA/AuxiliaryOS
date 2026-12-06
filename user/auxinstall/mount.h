/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_MOUNT_INTERNAL_H
#define AUXINSTALL_MOUNT_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

struct auxinstall_mount_credentials {
	uid_t uid;
	gid_t gid;
};

struct auxinstall_mount_ops {
	int (*open_fuse)(void *context);
	int (*attach)(void *context, int fuse_fd);
	int (*detach)(void *context);
	void *context;
};

#define AUXINSTALL_MOUNT_RELAY_RESPONSE \
	"{\"v\":1,\"ok\":true,\"relay\":true}\n"

struct auxinstall_mount_proxy {
	int lease_fd;
	int fuse_fd;
	bool mounted;
};

extern const struct auxinstall_mount_ops auxinstall_mount_real_ops;

int auxinstall_mount_format_options(char *buffer, size_t size, int fuse_fd,
	uid_t uid, gid_t gid);

void auxinstall_mount_proxy_init(struct auxinstall_mount_proxy *proxy);
bool auxinstall_mount_peer_allowed(uid_t uid, gid_t gid);
int auxinstall_mount_proxy_accept(struct auxinstall_mount_proxy *proxy,
	int client, uid_t uid, gid_t gid, const struct auxinstall_mount_ops *ops);
int auxinstall_mount_proxy_relay_handshake(int client);
int auxinstall_mount_proxy_poll(struct auxinstall_mount_proxy *proxy,
	const struct auxinstall_mount_ops *ops);
int auxinstall_mount_proxy_close(struct auxinstall_mount_proxy *proxy,
	const struct auxinstall_mount_ops *ops);

#endif
