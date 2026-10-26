/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_FUSE_LOWLEVEL_H
#define AUX_FUSE_LOWLEVEL_H
#include<fuse3/fuse_common.h>
#include<sys/stat.h>
#include<sys/statvfs.h>
typedef uint64_t fuse_ino_t;
typedef struct fuse_req*fuse_req_t;
struct fuse_session;
struct fuse_ctx{uid_t uid;gid_t gid;pid_t pid;mode_t umask;};
struct fuse_entry_param{
	fuse_ino_t ino;
	uint64_t generation;
	struct stat attr;
	double attr_timeout,entry_timeout;
};
struct fuse_buf{size_t size;unsigned flags;void*mem;int fd;off_t pos;};
struct fuse_lowlevel_ops{
	void(*init)(void*userdata,struct fuse_conn_info*conn);
	void(*destroy)(void*userdata);
	void(*lookup)(fuse_req_t req,fuse_ino_t parent,const char*name);
	void(*forget)(fuse_req_t req,fuse_ino_t ino,uint64_t nlookup);
	void(*getattr)(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi);
	void(*setattr)(fuse_req_t req,fuse_ino_t ino,struct stat*attr,int to_set,struct fuse_file_info*fi);
	void(*readlink)(fuse_req_t req,fuse_ino_t ino);
	void(*mkdir)(fuse_req_t req,fuse_ino_t parent,const char*name,mode_t mode);
	void(*unlink)(fuse_req_t req,fuse_ino_t parent,const char*name);
	void(*rmdir)(fuse_req_t req,fuse_ino_t parent,const char*name);
	void(*rename)(fuse_req_t req,fuse_ino_t parent,const char*name,fuse_ino_t newparent,const char*newname,unsigned flags);
	void(*open)(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi);
	void(*read)(fuse_req_t req,fuse_ino_t ino,size_t size,off_t off,struct fuse_file_info*fi);
	void(*write)(fuse_req_t req,fuse_ino_t ino,const char*buf,size_t size,off_t off,struct fuse_file_info*fi);
	void(*flush)(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi);
	void(*release)(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi);
	void(*fsync)(fuse_req_t req,fuse_ino_t ino,int datasync,struct fuse_file_info*fi);
	void(*opendir)(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi);
	void(*readdir)(fuse_req_t req,fuse_ino_t ino,size_t size,off_t off,struct fuse_file_info*fi);
	void(*releasedir)(fuse_req_t req,fuse_ino_t ino,struct fuse_file_info*fi);
	void(*fsyncdir)(fuse_req_t req,fuse_ino_t ino,int datasync,struct fuse_file_info*fi);
	void(*statfs)(fuse_req_t req,fuse_ino_t ino);
	void(*create)(fuse_req_t req,fuse_ino_t parent,const char*name,mode_t mode,struct fuse_file_info*fi);
	void(*readdirplus)(fuse_req_t req,fuse_ino_t ino,size_t size,off_t off,struct fuse_file_info*fi);
	void(*access)(fuse_req_t req,fuse_ino_t ino,int mask);
};
extern struct fuse_session*fuse_session_new(struct fuse_args*args,const struct fuse_lowlevel_ops*op,size_t size,void*userdata);
extern int fuse_session_mount(struct fuse_session*se,const char*mountpoint);
extern void fuse_session_unmount(struct fuse_session*se);
extern void fuse_session_destroy(struct fuse_session*se);
extern int fuse_session_loop(struct fuse_session*se);
extern void fuse_session_exit(struct fuse_session*se);
extern int fuse_session_exited(struct fuse_session*se);
extern int fuse_session_fd(struct fuse_session*se);
extern int fuse_session_receive_buf(struct fuse_session*se,struct fuse_buf*buf);
extern void fuse_session_process_buf(struct fuse_session*se,const struct fuse_buf*buf);
extern int fuse_set_signal_handlers(struct fuse_session*se);
extern void fuse_remove_signal_handlers(struct fuse_session*se);
extern void*fuse_req_userdata(fuse_req_t req);
extern const struct fuse_ctx*fuse_req_ctx(fuse_req_t req);
extern int fuse_req_interrupted(fuse_req_t req);
extern void fuse_req_interrupt_func(fuse_req_t req,void(*func)(fuse_req_t req,void*data),void*data);
extern void fuse_reply_none(fuse_req_t req);
extern int fuse_reply_err(fuse_req_t req,int err);
extern int fuse_reply_entry(fuse_req_t req,const struct fuse_entry_param*entry);
extern int fuse_reply_attr(fuse_req_t req,const struct stat*attr,double timeout);
extern int fuse_reply_open(fuse_req_t req,const struct fuse_file_info*fi);
extern int fuse_reply_create(fuse_req_t req,const struct fuse_entry_param*entry,const struct fuse_file_info*fi);
extern int fuse_reply_buf(fuse_req_t req,const char*buf,size_t size);
extern int fuse_reply_write(fuse_req_t req,size_t count);
extern int fuse_reply_statfs(fuse_req_t req,const struct statvfs*st);
extern int fuse_reply_readlink(fuse_req_t req,const char*link);
extern size_t fuse_add_direntry(fuse_req_t req,char*buf,size_t size,const char*name,const struct stat*st,off_t off);
extern size_t fuse_add_direntry_plus(fuse_req_t req,char*buf,size_t size,const char*name,const struct fuse_entry_param*entry,off_t off);
#endif
