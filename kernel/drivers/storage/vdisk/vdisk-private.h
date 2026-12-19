/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_VDISK_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_VDISK_PRIVATE_H
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/storage/vdisk.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/fs/filesystem.h>

#define VDISK_MAJOR 240U
#define VDISK_LIMIT 16U
#define VDISK_OBJECT_PATH "/kernel/storage/virtual-disk"
#define VDISK_EAGER_VALIDATE_BYTES (64U<<20)
#define VDISK_EAGER_VALIDATE_ENTRIES (1U<<24)

struct vdisk_source{
	file*file;
	uint64_t size;
	bool writable;
	bool block;
	dev_t rdev;
	dev_t fs_dev;
	uint64_t ino;
	uint64_t mount_id;
	char path[FILE_PATH_MAX];
	char name[FILE_NAME_MAX];
};

struct vdisk_device_info{
	unsigned slot;
	uint32_t instance;
	uint64_t generation;
	char name[FILE_NAME_MAX];
	char format[VDISK_FORMAT_MAX];
	uint64_t capacity;
	unsigned logical_block_size;
	unsigned cluster_size;
	bool read_only;
	bool partscan;
	bool dirty;
	unsigned chain_depth;
	char backing_file[FILE_PATH_MAX];
	char backing_format[VDISK_FORMAT_MAX];
	uint64_t cache_bytes;
};

struct vdisk_device_result{
	unsigned slot;
	uint32_t instance;
	uint64_t generation;
	char name[FILE_NAME_MAX];
	char format[VDISK_FORMAT_MAX];
	uint64_t capacity;
	unsigned logical_block_size;
	bool read_only;
	bool partscan;
	unsigned chain_depth;
	uint64_t cache_bytes;
};

extern int vdisk_source_open_file(file*fo,bool writable,vdisk_source**out);
extern int vdisk_source_open_relative(vdisk_source*base,const char*path,
	bool writable,vdisk_source**out);
extern void vdisk_source_close(vdisk_source*source);
extern bool vdisk_source_same(const vdisk_source*a,const vdisk_source*b);

extern int vdisk_open_chain(vdisk_source*source,const char*format,
	const vdisk_open_options*options,unsigned depth,vdisk_image**out);
extern int vdisk_open_chain_at(vdisk_source*source,const char*format,
	const vdisk_open_options*options,unsigned depth,
	vdisk_source*const*ancestors,unsigned ancestor_count,vdisk_image**out);
extern int vdisk_open_source_owned(vdisk_source*source,const char*format,
	const vdisk_open_options*options,unsigned depth,vdisk_image**out);
extern int vdisk_chain_resolve(vdisk_image*image,
	const vdisk_open_options*options,unsigned depth,
	vdisk_source*const*ancestors,unsigned ancestor_count);

extern int vdisk_device_create(file*backing,const char*format,bool read_only,
	bool partscan,uint64_t cache_bytes,struct vdisk_device_result*out);
extern int vdisk_device_find_instance(uint32_t instance,unsigned*slot);
extern int vdisk_device_info_get(unsigned slot,struct vdisk_device_info*out);
extern int vdisk_device_inspect_write(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation,
	ipcbus_writer*w);
extern int vdisk_device_backing_write(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation,
	ipcbus_writer*w);
extern int vdisk_device_chain_write(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation,
	ipcbus_writer*w);
extern int vdisk_device_snapshots_write(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation,
	ipcbus_writer*w);
extern int vdisk_device_flush_slot(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation);
extern int vdisk_device_detach_slot(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation);

extern void vdisk_object_configured(unsigned slot);
extern void vdisk_object_unconfigured(unsigned slot);
extern void vdisk_object_changed(unsigned slot,const char*property);
extern size_t qcow2_live_state_count(void);
#ifdef CONFIG_FULL_SELFTEST
extern void qcow2_test_set_validation_limit(uint64_t bytes);
extern size_t qcow2_validation_refcount_misses(void);
extern size_t vdisk_source_test_block_parent_opens(void);
#endif
#endif
