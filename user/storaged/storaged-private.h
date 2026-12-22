/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * storaged on the bus. It watches the block devices the kernel publishes,
 * mounts the removable ones with the flags untrusted media needs, and
 * formats a device when it is asked to. The mount manager is the front end;
 * everything here is what it talks to.
 */

#ifndef USER_STORAGED_PRIVATE_H
#define USER_STORAGED_PRIVATE_H

#include<ipcbus.h>
#include<signal.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>

/* Where the service answers, and where the kernel announces device changes. */
#define STORAGED_BUS_PATH "/system/storage"
#define STORAGED_UEVENT_PATH "/kernel/uevent"
#define STORAGED_UEVENT_NAME "Events"
/* The one directory the service mounts into; a target outside it is refused. */
#define STORAGED_MEDIA_ROOT "/media"
/* The group of the accounts that may manage the volumes of the system. */
#define STORAGED_STORAGE_GROUP "storage"

#define STORAGED_DEVICE_MAX 64
#define STORAGED_NAME_MAX 32
#define STORAGED_LABEL_MAX 64
#define STORAGED_PATH_MAX 256
#define STORAGED_FILESYSTEM_MAX 32
#define STORAGED_OPTIONS_MAX 256
#define STORAGED_MOUNTS_MAX 32

/* A volume is a block device that can hold a filesystem. */
typedef struct storaged_volume{
	char device[STORAGED_DEVICE_MAX];
	char name[STORAGED_NAME_MAX];
	char label[STORAGED_LABEL_MAX];
	char parent[STORAGED_DEVICE_MAX];
	char filesystem[STORAGED_FILESYSTEM_MAX];
	char mount_point[STORAGED_PATH_MAX];
	uint64_t size;
	/* The partition number on the disk, or zero when it is the whole disk. */
	int partition;
	bool removable;
	bool read_only;
	bool mounted;
}storaged_volume;

typedef struct storaged_volumes{
	storaged_volume*entries;
	size_t count;
	size_t capacity;
}storaged_volumes;

/* A mount the service made itself: it knows what it mounted, and where. */
typedef struct storaged_mount{
	char device[STORAGED_DEVICE_MAX];
	char target[STORAGED_PATH_MAX];
	uid_t uid;
	gid_t gid;
}storaged_mount;

/* How the service reaches the kernel; a test swaps in its own. */
typedef struct storaged_ops{
	/* The block devices the kernel knows, each already described. */
	int(*scan)(int bus,storaged_volumes*volumes);
	/* Mount one device; the flags and the data are what the policy built. */
	int(*mount)(const char*source,const char*target,const char*type,
		unsigned long flags,const char*data);
	/* Unmount one target; the flags are MNT_DETACH and the like. */
	int(*unmount)(const char*target,unsigned long flags);
	/* Create a filesystem of the named type on the device. */
	int(*format)(const storaged_volume*volume,const char*type,const char*label);
	/* Whether the kernel's mount table says a device is mounted now. */
	bool(*is_mounted)(const char*device);
}storaged_ops;

extern const storaged_ops storaged_default_ops;

typedef struct storaged{
	const storaged_ops*ops;
	const char*path;
	int bus;
	int volumes;
	int events;
	int uevents;
	storaged_volumes list;
	/* The mounts this service made, and may undo. */
	storaged_mount*mounts;
	size_t mount_count;
	size_t mount_capacity;
	/* Moves each time the published volumes change. */
	uint64_t generation;
	/* Devices came or went since the last pass. */
	bool dirty;
	/* A failed scan is retried by a timer, never by a zero-delay poll loop. */
	uint64_t retry_due;
	uint64_t retry_delay_ms;
}storaged;

/* The volumes the kernel publishes, described for the list and the calls. */
extern int storaged_scan(int bus,storaged_volumes*volumes);
extern void storaged_volumes_clear(storaged_volumes*volumes);
extern int storaged_volumes_add(storaged_volumes*volumes,const storaged_volume*volume);
extern storaged_volume*storaged_volumes_find(
	storaged_volumes*volumes,const char*device
);

/*
 * The flags every mount gets: media that can be taken away never runs a
 * program of its own, never carries a setuid bit and never brings a
 * device file along. A caller cannot ask for these to go away.
 */
extern unsigned long storaged_mount_flags(void);
/*
 * Turn a request's options into mount flags and the filesystem's own data.
 * Only the options the policy knows are taken: the ones that would let
 * media run as root, and the ones that would let a caller name the owner
 * of the files, are refused rather than passed on.
 */
extern int storaged_parse_options(
	unsigned long*flags,char*data,size_t size,const char*text
);
/* The same, and whether the caller itself asked to write. */
extern int storaged_parse_mount_options(
	unsigned long*flags,char*data,size_t size,const char*text,bool*asked_write
);
/*
 * The owner the media is mounted for: the account that asked for it.
 * The caller does not name it, and may not.
 */
extern int storaged_owner_options(uid_t uid,gid_t gid,char*data,size_t size);
/*
 * The masks the media's own permissions are narrowed by: the service
 * says them, and a caller that names them is refused.
 */
extern int storaged_mode_options(char*data,size_t size);
/* The filesystems the service may mount, and the ones it may write. */
extern bool storaged_filesystem_allowed(const char*type);
extern bool storaged_format_filesystem_allowed(const char*type);
/* Whether two names are the same filesystem, as the kernel names them. */
extern bool storaged_filesystem_same(const char*one,const char*other);
/* The directory a volume is mounted in, named after its label when it has one. */
extern int storaged_mount_point(const storaged_volume*volume,char*out,size_t size);
/* A label as a directory name: nothing that could leave the media root. */
extern int storaged_label_name(const char*label,char*out,size_t size);
/* A mount target: inside the media root, and no way out of it. */
extern bool storaged_target_valid(const char*target);
/*
 * The mount point, and the directories above it that are not there yet.
 * Every step is made under the root that is given, and no step follows a
 * symbolic link: a link under the root cannot take the mount out of it.
 */
extern int storaged_make_target(const char*root,const char*target);
/* The number of a group, as the group file gives it. */
extern bool storaged_group_id(const char*name,gid_t*gid);
/* The filesystem type of a device that is not mounted, from its superblock. */
extern int storaged_probe_filesystem(
	const char*device,char*out,size_t size,char*label,size_t label_size
);
/* Whether the kernel's mount table says a device is mounted right now. */
extern bool storaged_device_mounted(const char*device);

/* Create a FAT filesystem on an open device. */
extern int storaged_format_fat(int fd,uint64_t bytes,const char*label);
/* Validate the size arithmetic without requiring a sparse backing device. */
extern int storaged_format_size_supported(uint64_t bytes,bool*fat32);
/*
 * Formatting destroys what is on the device, so only root may ask for it.
 * Mounting and unmounting are the account of the service and the members
 * of its group: the media is readable anyway, and what the policy adds is
 * the flags untrusted media needs.
 */
extern bool storaged_format_allowed(uid_t caller);

/* The service on the bus. */
extern int storaged_open(storaged*state,const char*path,const storaged_ops*ops);
extern void storaged_close(storaged*state);
extern int storaged_step(storaged*state,int timeout_ms);
extern int storaged_run(storaged*state,volatile sig_atomic_t*stopping);
extern int storaged_refresh(storaged*state);
extern void storaged_write_volumes(ipcbus_writer*writer,const storaged_volumes*volumes);

#endif
