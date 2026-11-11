/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_ZIPFS_ZIPFS_H
#define KERNEL_FS_ZIPFS_ZIPFS_H

#include<kernel/fs/filesystem.h>
#include<kernel/task/sync.h>
#include<zip.h>
#include"zipfs-limits.h"

#define ZIPFS_SKIP 1

typedef struct zipfs_node zipfs_node;
typedef struct zipfs_state zipfs_state;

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
};

struct zipfs_state{
	mutex lock;
	filesystem*fs;
	file*backing;
	zip_t*archive;
	zipfs_node*root;
	zipfs_node*all;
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
	unsigned char*cache;
	size_t cache_size;
	off_t cache_pos;
	bool seekable;
}zipfs_handle;

extern zipfs_state*zipfs_state_of(file*fo);
extern int zipfs_state_check(zipfs_state*state);
extern int zipfs_open_entry(zipfs_state*state,zipfs_node*node,zip_file_t**out);
extern int zipfs_error(zip_file_t*file,int zip_error,int system_error);
extern zipfs_node*zipfs_child(zipfs_node*parent,const char*name);
extern int zipfs_mount_url(filesystem*fs,file*root,file*backing,const char*description,size_t length);
extern int zipfs_mount_url_mode(filesystem*fs,file*root,file*backing,const char*description,size_t length,bool strict);
extern int zipfs_umount(filesystem*fs);

#endif
