/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef AUXILIARYOS_USER_FILE_TREE_H
#define AUXILIARYOS_USER_FILE_TREE_H

#include<stdbool.h>
#include<stddef.h>
#include<time.h>
#include<sys/stat.h>
#include<sys/types.h>

/* How many levels of a tree keep their descriptors: those further up are opened again. */
#define TREE_OPEN_LEVELS 16U

typedef struct tree_dir{
	int fd,flags;
	bool pinned;	/* ".." of the directory below does not lead back here */
	dev_t dev;
	ino_t ino;
}tree_dir;

typedef struct tree_names{
	char*data;
	size_t size,capacity,at;
}tree_names;

typedef struct tree_path{
	char*text;
	size_t length,capacity;
}tree_path;

/* An entry: name in the directory dir, and path in messages. */
typedef struct tree_place{
	int dir;
	const char*name,*path;
}tree_place;

typedef struct tree_item{
	size_t name;	/* where its name is in the names of the record */
	mode_t mode;	/* 0 at the end of a directory */
	dev_t dev;
	ino_t ino;
	off_t size;
	struct timespec modified;
}tree_item;

/* What was copied, in the order of the walk, for a move to remove that and nothing else. */
typedef struct tree_record{
	tree_item*items;
	size_t count,capacity;
	tree_names names;
}tree_record;

extern int tree_enter(int parent,const char*name,int flags,bool follow,const struct stat*seen,tree_dir*dir);
extern int tree_enter_made(int parent,const char*name,tree_dir*dir);
extern bool tree_is(const tree_dir*dir,const struct stat*st);
extern void tree_leave(tree_dir*dir);
extern void tree_spare(tree_dir*dir);
extern int tree_return(tree_dir*parent,const tree_dir*child);
extern int tree_read(int fd,tree_names*names);
extern const char*tree_next(tree_names*names);
extern void tree_names_free(tree_names*names);
extern int tree_path_add(tree_path*path,const char*name);
extern void tree_path_cut(tree_path*path,size_t length);
extern int tree_place_open(const char*path,tree_place*place);
extern void tree_place_close(tree_place*place);
extern int tree_record_add(tree_record*record,const char*name,const struct stat*st);
extern int tree_record_end(tree_record*record);
extern int tree_record_remove(const tree_record*record,const tree_place*top,void(*report)(const char*path));
extern void tree_record_free(tree_record*record);

#endif
