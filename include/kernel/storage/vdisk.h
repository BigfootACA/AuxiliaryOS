/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_STORAGE_VDISK_H
#define _KERNEL_STORAGE_VDISK_H
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#ifdef __cplusplus
extern "C"{
#endif

#define VDISK_MAX_CHAIN_DEPTH 16U
#define VDISK_DEFAULT_CACHE_BYTES (16U<<20)
#define VDISK_MAX_CACHE_BYTES (16U<<20)
#define VDISK_FORMAT_MAX 32U

typedef struct vdisk_source vdisk_source;
typedef struct vdisk_image vdisk_image;
typedef struct vdisk_format vdisk_format;

typedef enum vdisk_capability{
	VDISK_CAP_READ      = BIT(0),
	VDISK_CAP_WRITE     = BIT(1),
	VDISK_CAP_FLUSH     = BIT(2),
	VDISK_CAP_DISCARD   = BIT(3),
	VDISK_CAP_SNAPSHOTS = BIT(4),
}vdisk_capability;

typedef enum vdisk_map_type{
	VDISK_MAP_UNALLOCATED,
	VDISK_MAP_ZERO,
	VDISK_MAP_DATA,
	VDISK_MAP_COMPRESSED,
}vdisk_map_type;

typedef struct vdisk_map{
	vdisk_map_type type;
	uint64_t offset;
	uint64_t length;
}vdisk_map;

typedef struct vdisk_snapshot{
	uint32_t id;
	char*id_str;
	char*name;
	uint64_t vm_state_size;
	uint64_t disk_size;
	uint32_t date_sec;
	uint32_t date_nsec;
	uint64_t vm_clock_nsec;
	uint64_t icount;
	uint32_t extra_data_size;
}vdisk_snapshot;

typedef struct vdisk_probe_result{
	const vdisk_format*format;
	unsigned score;
}vdisk_probe_result;

typedef struct vdisk_open_options{
	bool read_only;
	bool allow_parent;
	uint64_t cache_bytes;
	uint32_t max_depth;
}vdisk_open_options;

typedef struct vdisk_info{
	char format[VDISK_FORMAT_MAX];
	uint64_t virtual_size;
	unsigned logical_block_size;
	unsigned cluster_size;
	bool read_only;
	bool dirty;
	bool has_backing;
	char backing_file[FILE_PATH_MAX];
	char backing_format[VDISK_FORMAT_MAX];
	unsigned chain_depth;
	uint64_t cache_bytes;
	size_t snapshot_count;
	const vdisk_snapshot*snapshots;
}vdisk_info;

struct vdisk_format{
	const char*name;
	const char*const*aliases;
	const char*const*extensions;
	uint32_t capabilities;
	int(*probe)(vdisk_source*source,vdisk_probe_result*result);
	int(*open)(vdisk_source*source,const vdisk_open_options*options,
		vdisk_image**out);
	void(*close)(vdisk_image*image);
	int(*map)(vdisk_image*image,uint64_t offset,vdisk_map*map);
	int(*read)(vdisk_image*image,uint64_t offset,void*buff,size_t length);
	int(*write)(vdisk_image*image,uint64_t offset,const void*buff,
		size_t length);
	int(*flush)(vdisk_image*image);
	int(*discard)(vdisk_image*image,uint64_t offset,uint64_t length);
	int(*inspect)(vdisk_image*image,vdisk_info*info);
};

struct vdisk_image{
	const vdisk_format*format;
	vdisk_source*source;
	vdisk_open_options options;
	void*private;
	uint64_t virtual_size;
	unsigned logical_block_size;
	unsigned cluster_size;
	bool read_only;
	bool has_backing;
	char backing_file[FILE_PATH_MAX];
	char backing_format[VDISK_FORMAT_MAX];
	unsigned depth;
	struct vdisk_image*parent;
};

#define REGISTER_VDISK_FORMAT(_desc) \
	INITDATA(vdisk_format_##_desc,INITDATA_VDISK_FORMAT,&(_desc))

extern size_t vdisk_format_count(void);
extern const vdisk_format*vdisk_format_at(size_t index);
extern const vdisk_format*vdisk_format_find(const char*name);
extern int vdisk_probe(vdisk_source*source,const vdisk_format**format,
	unsigned*score);
extern int vdisk_open_file(file*fo,const char*format,
	const vdisk_open_options*options,vdisk_image**out);
extern int vdisk_open_source(vdisk_source*source,const char*format,
	const vdisk_open_options*options,vdisk_image**out);
extern void vdisk_close(vdisk_image*image);
extern int vdisk_read(vdisk_image*image,uint64_t offset,void*buff,
	size_t length);
extern int vdisk_write(vdisk_image*image,uint64_t offset,const void*buff,
	size_t length);
extern int vdisk_flush(vdisk_image*image);
extern int vdisk_inspect(vdisk_image*image,vdisk_info*info);
extern unsigned vdisk_chain_depth(const vdisk_image*image);
extern uint64_t vdisk_source_size(vdisk_source*source);
extern int vdisk_source_read(vdisk_source*source,uint64_t offset,void*buff,
	size_t length);
extern int vdisk_source_write(vdisk_source*source,uint64_t offset,
	const void*buff,size_t length);
extern int vdisk_source_flush(vdisk_source*source);
extern bool vdisk_source_writable(vdisk_source*source);
extern const char*vdisk_source_path(vdisk_source*source);

#ifdef __cplusplus
}
#endif
#endif
