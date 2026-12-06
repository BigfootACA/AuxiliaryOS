/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DEVFS_POLICY_H
#define _KERNEL_DEVFS_POLICY_H
#include<sys/stat.h>
#include<kernel/fs/filesystem.h>

struct ipcbus_writer;
struct ipcbus_kread;

#define DEVFS_POLICY_CLASS_MAX 32U
#define DEVFS_POLICY_LABEL_MAX 64U
#define DEVFS_POLICY_RULES_MAX 128U
#define DEVFS_POLICY_BYTES_MAX 65536U

typedef struct devfs_policy_fields{
	mode_t mode;
	uid_t uid;
	gid_t gid;
	char class[DEVFS_POLICY_CLASS_MAX];
	char label[DEVFS_POLICY_LABEL_MAX];
	uint64_t generation;
	bool set_mode;
	bool set_uid;
	bool set_gid;
}devfs_policy_fields;

typedef struct devfs_policy_rule{
	char path[FILE_PATH_MAX];
	mode_t mode;
	uid_t uid;
	gid_t gid;
	char class[DEVFS_POLICY_CLASS_MAX];
	char label[DEVFS_POLICY_LABEL_MAX];
	bool set_mode;
	bool set_uid;
	bool set_gid;
}devfs_policy_rule;

extern void devfs_policy_lookup(const char*name,devfs_policy_fields*fields);
extern uint64_t devfs_policy_generation(void);
extern void devfs_policy_lock(void);
extern void devfs_policy_unlock(void);
extern int devfs_policy_load(const void*data,size_t len);
extern int devfs_policy_bus_init(void);
extern int devtmpfs_policy_reapply(void);
extern int devtmpfs_policy_nodes_read(struct ipcbus_writer*w,
	const struct ipcbus_kread*read,void*priv);

#endif
