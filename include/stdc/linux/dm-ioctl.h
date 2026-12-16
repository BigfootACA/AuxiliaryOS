/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _LINUX_DM_IOCTL_H
#define _LINUX_DM_IOCTL_H

#include<stdint.h>
#include<sys/ioctl.h>

#define DM_DIR "mapper"
#define DM_CONTROL_NODE "control"
#define DM_MAX_TYPE_NAME 16
#define DM_NAME_LEN 128
#define DM_UUID_LEN 129

#define DM_VERSION_MAJOR 4
#define DM_VERSION_MINOR 50
#define DM_VERSION_PATCHLEVEL 0

struct dm_ioctl{
	uint32_t version[3];
	uint32_t data_size;
	uint32_t data_start;
	uint32_t target_count;
	int32_t open_count;
	uint32_t flags;
	uint32_t event_nr;
	uint32_t padding;
	uint64_t dev;
	char name[DM_NAME_LEN];
	char uuid[DM_UUID_LEN];
	char data[7];
};

struct dm_target_spec{
	uint64_t sector_start;
	uint64_t length;
	int32_t status;
	uint32_t next;
	char target_type[DM_MAX_TYPE_NAME];
};

#define DM_IOCTL 0xfd

enum{
	DM_VERSION_CMD=0,
	DM_REMOVE_ALL_CMD,
	DM_LIST_DEVICES_CMD,
	DM_DEV_CREATE_CMD,
	DM_DEV_REMOVE_CMD,
	DM_DEV_RENAME_CMD,
	DM_DEV_SUSPEND_CMD,
	DM_DEV_STATUS_CMD,
	DM_DEV_WAIT_CMD,
	DM_TABLE_LOAD_CMD,
	DM_TABLE_CLEAR_CMD,
	DM_TABLE_DEPS_CMD,
	DM_TABLE_STATUS_CMD,
};

#define DM_VERSION      _IOWR(DM_IOCTL,DM_VERSION_CMD,struct dm_ioctl)
#define DM_DEV_CREATE   _IOWR(DM_IOCTL,DM_DEV_CREATE_CMD,struct dm_ioctl)
#define DM_DEV_REMOVE   _IOWR(DM_IOCTL,DM_DEV_REMOVE_CMD,struct dm_ioctl)
#define DM_DEV_SUSPEND  _IOWR(DM_IOCTL,DM_DEV_SUSPEND_CMD,struct dm_ioctl)
#define DM_DEV_STATUS   _IOWR(DM_IOCTL,DM_DEV_STATUS_CMD,struct dm_ioctl)
#define DM_TABLE_LOAD   _IOWR(DM_IOCTL,DM_TABLE_LOAD_CMD,struct dm_ioctl)
#define DM_TABLE_CLEAR  _IOWR(DM_IOCTL,DM_TABLE_CLEAR_CMD,struct dm_ioctl)

#define DM_READONLY_FLAG         (1U<<0)
#define DM_SUSPEND_FLAG          (1U<<1)
#define DM_PERSISTENT_DEV_FLAG   (1U<<3)
#define DM_STATUS_TABLE_FLAG     (1U<<4)
#define DM_ACTIVE_PRESENT_FLAG   (1U<<5)
#define DM_INACTIVE_PRESENT_FLAG (1U<<6)
#define DM_BUFFER_FULL_FLAG      (1U<<8)
#define DM_SKIP_BDGET_FLAG       (1U<<9)
#define DM_SKIP_LOCKFS_FLAG      (1U<<10)
#define DM_NOFLUSH_FLAG          (1U<<11)
#define DM_QUERY_INACTIVE_TABLE_FLAG (1U<<12)
#define DM_UEVENT_GENERATED_FLAG (1U<<13)
#define DM_UUID_FLAG             (1U<<14)
#define DM_SECURE_DATA_FLAG      (1U<<15)
#define DM_DATA_OUT_FLAG         (1U<<16)

#endif
