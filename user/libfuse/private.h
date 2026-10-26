/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USER_LIBFUSE_PRIVATE_H
#define USER_LIBFUSE_PRIVATE_H
#include<fuse3/fuse_lowlevel.h>
#include<fuse3/fuse.h>
#include<linux/fuse.h>
#define FUSE_BUFSIZE 65536U
struct fuse_req{
	struct fuse_req*next;
	struct fuse_session*se;
	fuse_in_header in;
	struct fuse_ctx ctx;
	int interrupted;
	void(*interrupt)(fuse_req_t req,void*data);
	void*interrupt_data;
};
struct fuse_session{
	struct fuse_lowlevel_ops op;
	void*userdata;
	struct fuse_req*requests;
	int fd;
	int exited;
	int destroyed;
	char*mountpoint;
	char options[1024];
	char source[256];
	char type[256];
	unsigned long mount_flags;
	struct fuse_config config;
};
extern void fuse_stat_to_attr(const struct stat*st,fuse_attr*attr);
extern void fuse_entry_encode(const struct fuse_entry_param*entry,fuse_entry_out*out);
extern int fuse_send(fuse_req_t req,int error,const void*buf,size_t size);
extern int fuse_session_options(struct fuse_session*se,struct fuse_args*args);
#endif
