/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_FUSE_H
#define AUX_FUSE_H
#include<fuse3/fuse_lowlevel.h>
#include<fuse3/fuse_opt.h>
#include<time.h>
#ifndef UTIME_NOW
#define UTIME_NOW ((1L<<30)-1)
#define UTIME_OMIT ((1L<<30)-2)
#endif
struct fuse;
enum fuse_readdir_flags{FUSE_READDIR_PLUS=1};
enum fuse_fill_dir_flags{FUSE_FILL_DIR_PLUS=2};
typedef int(*fuse_fill_dir_t)(void*buf,const char*name,const struct stat*st,off_t off,enum fuse_fill_dir_flags flags);
struct fuse_config{
	int set_gid;unsigned gid;int set_uid;unsigned uid;int set_mode;unsigned umask;
	double entry_timeout,negative_timeout,attr_timeout;
	int intr,intr_signal,remember,hard_remove,use_ino,readdir_ino,direct_io,kernel_cache,auto_cache;
	int ac_attr_timeout_set;double ac_attr_timeout;int nullpath_ok;
};
struct fuse_context{struct fuse*fuse;uid_t uid;gid_t gid;pid_t pid;void*private_data;mode_t umask;};
struct fuse_operations{
	int(*getattr)(const char*path,struct stat*st,struct fuse_file_info*fi);
	int(*readlink)(const char*path,char*buf,size_t size);
	int(*mknod)(const char*path,mode_t mode,dev_t rdev);
	int(*mkdir)(const char*path,mode_t mode);
	int(*unlink)(const char*path);
	int(*rmdir)(const char*path);
	int(*symlink)(const char*target,const char*path);
	int(*rename)(const char*from,const char*to,unsigned flags);
	int(*link)(const char*from,const char*to);
	int(*chmod)(const char*path,mode_t mode,struct fuse_file_info*fi);
	int(*chown)(const char*path,uid_t uid,gid_t gid,struct fuse_file_info*fi);
	int(*truncate)(const char*path,off_t size,struct fuse_file_info*fi);
	int(*open)(const char*path,struct fuse_file_info*fi);
	int(*read)(const char*path,char*buf,size_t size,off_t off,struct fuse_file_info*fi);
	int(*write)(const char*path,const char*buf,size_t size,off_t off,struct fuse_file_info*fi);
	int(*statfs)(const char*path,struct statvfs*st);
	int(*flush)(const char*path,struct fuse_file_info*fi);
	int(*release)(const char*path,struct fuse_file_info*fi);
	int(*fsync)(const char*path,int datasync,struct fuse_file_info*fi);
	int(*opendir)(const char*path,struct fuse_file_info*fi);
	int(*readdir)(const char*path,void*buf,fuse_fill_dir_t fill,off_t off,struct fuse_file_info*fi,enum fuse_readdir_flags flags);
	int(*releasedir)(const char*path,struct fuse_file_info*fi);
	int(*fsyncdir)(const char*path,int datasync,struct fuse_file_info*fi);
	void*(*init)(struct fuse_conn_info*conn,struct fuse_config*cfg);
	void(*destroy)(void*private_data);
	int(*access)(const char*path,int mask);
	int(*create)(const char*path,mode_t mode,struct fuse_file_info*fi);
	int(*utimens)(const char*path,const struct timespec tv[2],struct fuse_file_info*fi);
};
extern struct fuse*fuse_new(struct fuse_args*args,const struct fuse_operations*op,size_t size,void*data);
extern int fuse_mount(struct fuse*f,const char*mountpoint);
extern void fuse_unmount(struct fuse*f);
extern int fuse_loop(struct fuse*f);
extern void fuse_destroy(struct fuse*f);
extern void fuse_exit(struct fuse*f);
extern struct fuse_context*fuse_get_context(void);
extern struct fuse_session*fuse_get_session(struct fuse*f);
extern int fuse_main_real(int argc,char**argv,const struct fuse_operations*op,size_t size,void*data);
#define fuse_main(argc,argv,op,data) fuse_main_real(argc,argv,op,sizeof(*(op)),data)
#endif
