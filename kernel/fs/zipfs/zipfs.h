/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_ZIPFS_ZIPFS_H
#define KERNEL_FS_ZIPFS_ZIPFS_H

#include<kernel/fs/filesystem.h>
#include<kernel/mm/page.h>
#include<kernel/task/sync.h>
#include<zip.h>
#include"zipfs-limits.h"

#define ZIPFS_SKIP 1

typedef struct zipfs_node zipfs_node;
typedef struct zipfs_state zipfs_state;
typedef struct zipfs_chunk zipfs_chunk;

/* A decompressed entry, shared by every open of it and charged to the first. */
typedef struct zipfs_content{
	size_t users;
	size_t count;
	page*pages[];
}zipfs_content;

struct zipfs_node{
	zipfs_node*next;
	zipfs_node*all_next;
	zipfs_node*children;
	zipfs_node*parent;
	char*path;
	const char*name;
	zip_uint64_t index;
	uint64_t ino;
	uint64_t size;
	int64_t mtime;
	mode_t mode;
	file_type type;
	zip_uint16_t method;
	zip_uint16_t encryption;
	bool explicit_entry;
	zipfs_content*content;
};

struct zipfs_state{
	mutex lock;
	filesystem*fs;
	file*backing;
	zip_t*archive;
	zipfs_node*root;
	zipfs_node*all;
	/* The pages the index lives in, charged to whoever mounted it. */
	zipfs_chunk*chunks;
	size_t chunk_bytes;
	/* What the archive library holds for this mount, charged the same way. */
	struct cgroup_memory_reservation*footprint;
	size_t footprint_bytes;
	char canonical[FILE_PATH_MAX];
	uint64_t archive_size;
	uint64_t central_offset;
	uint64_t index_bytes;
	uint64_t next_ino;
	int64_t modify;
	uint64_t modify_nsec;
	int64_t change;
	uint64_t change_nsec;
	bool has_modify;
	bool has_change;
	bool stale;
	bool strict;
};

typedef struct zipfs_handle{
	zipfs_node*node;
	zip_file_t*file;
	zipfs_content*content;
	off_t cache_pos;
	bool seekable;
}zipfs_handle;

/* A page charged to the current memory cgroup, uncharged when freed. */
extern page*zipfs_page_new(void);
extern zipfs_state*zipfs_state_of(file*fo);
extern int zipfs_state_check(zipfs_state*state);
extern int zipfs_open_entry(zipfs_state*state,zipfs_node*node,zip_file_t**out);
extern int zipfs_error(zip_file_t*file,int zip_error,int system_error);
extern zipfs_node*zipfs_child(zipfs_node*parent,const char*name);
extern int zipfs_mount_url(filesystem*fs,file*root,file*backing,const char*description,size_t length);
extern int zipfs_mount_url_mode(filesystem*fs,file*root,file*backing,const char*description,size_t length,bool strict);
extern int zipfs_umount(filesystem*fs);

#endif
