/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_BLOCK_LOOP_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_BLOCK_LOOP_PRIVATE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<linux/loop.h>
#include<kernel/fs/filesystem.h>

typedef struct gendisk gendisk;

#define LOOP_MAJOR 7U
#define LOOP_LIMIT 16U
#define LOOP_OBJECT_PATH "/kernel/block/loop"
#define LOOP_MIN_BLOCK 512U

struct loop_device_config{
	file*backing;
	uint64_t offset_bytes;
	uint64_t size_limit_bytes;
	bool read_only;
	bool autoclear;
	bool partscan;
	bool direct_io;
	bool private_copy;
	unsigned logical_block_bytes;
	char file_name[LO_NAME_SIZE];
};

struct loop_backing_info{
	bool configured;
	uint64_t offset_bytes;
	uint64_t size_limit_bytes;
	bool read_only;
	bool autoclear;
	bool partscan;
	bool direct_io;
	bool private_copy;
	unsigned logical_block_bytes;
};

/* All calls take references the caller owns; loop_configure takes its own
 * reference of backing. */
extern int loop_configure(const struct loop_device_config*config,char*name,
	size_t name_size);
extern int loop_configure_slot(unsigned index,const struct loop_device_config*config,
	char*name,size_t name_size);
extern int loop_detach(const char*name);
extern int loop_resize(const char*name,uint64_t size_limit_bytes);
extern int loop_set_flags(const char*name,bool autoclear,bool direct_io);
extern int loop_backing_info(const char*name,struct loop_backing_info*out);

/* loop-objects.c: keep the object state in step with the core. */
extern void loop_object_configured(const char*name);
extern void loop_object_unconfigured(const char*name);
extern void loop_object_changed(const char*name,const char*property);
#ifdef CONFIG_FULL_SELFTEST
typedef void(*loop_detach_test_hook)(gendisk*disk,void*private);
extern void loop_set_detach_test_hook(loop_detach_test_hook hook,void*private);
typedef void(*loop_open_test_hook)(gendisk*disk,void*private);
extern void loop_set_open_test_hook(loop_open_test_hook hook,void*private);
extern void loop_set_remove_test_hook(loop_open_test_hook hook,void*private);
#endif
#endif
