/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_FUSE_COMMON_H
#define AUX_FUSE_COMMON_H
#include<stdint.h>
#include<stddef.h>
#include<sys/types.h>
#define FUSE_MAJOR_VERSION 3
#define FUSE_MINOR_VERSION 16
#define FUSE_MAKE_VERSION(major,minor) ((major)*100+(minor))
#define FUSE_VERSION FUSE_MAKE_VERSION(FUSE_MAJOR_VERSION,FUSE_MINOR_VERSION)
#define FUSE_CAP_ASYNC_READ (1U<<0)
#define FUSE_CAP_READDIRPLUS (1U<<13)
#define FUSE_SET_ATTR_MODE (1U<<0)
#define FUSE_SET_ATTR_UID (1U<<1)
#define FUSE_SET_ATTR_GID (1U<<2)
#define FUSE_SET_ATTR_SIZE (1U<<3)
#define FUSE_SET_ATTR_ATIME (1U<<4)
#define FUSE_SET_ATTR_MTIME (1U<<5)
#define FUSE_SET_ATTR_ATIME_NOW (1U<<7)
#define FUSE_SET_ATTR_MTIME_NOW (1U<<8)
struct fuse_args{int argc;char**argv;int allocated;};
#define FUSE_ARGS_INIT(argc,argv) {argc,argv,0}
struct fuse_file_info{
	int flags;
	unsigned writepage:1,direct_io:1,keep_cache:1,flush:1,nonseekable:1;
	unsigned flock_release:1,cache_readdir:1,noflush:1,parallel_direct_writes:1;
	unsigned padding:23;
	unsigned padding2;
	uint64_t fh;
	uint64_t lock_owner;
	uint32_t poll_events;
};
struct fuse_conn_info{
	unsigned proto_major,proto_minor,max_write,max_read,max_readahead;
	unsigned capable,want,max_background,congestion_threshold,time_gran;
};
struct fuse_cmdline_opts{
	int singlethread,foreground,debug;
	char*mountpoint;
	int show_version,show_help,clone_fd;
	unsigned max_idle_threads,max_threads;
};
extern int fuse_parse_cmdline(struct fuse_args*args,struct fuse_cmdline_opts*opts);
extern int fuse_opt_add_arg(struct fuse_args*args,const char*arg);
extern void fuse_opt_free_args(struct fuse_args*args);
extern int fuse_daemonize(int foreground);
#endif
