/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define FUSE_USE_VERSION 31
#include<fuse3/fuse.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/statfs.h>

static int backing(const char*path,char*out,size_t size){
	const char*root=fuse_get_context()->private_data;
	int n=snprintf(out,size,"%s%s",root,path);
	return n<0||(size_t)n>=size?-ENAMETOOLONG:0;
}
static int pass_getattr(const char*path,struct stat*st,struct fuse_file_info*fi){
	char full[1024];int r=backing(path,full,sizeof(full));
	if(r)return r;
	return (fi?fstat((int)fi->fh,st):lstat(full,st))<0?-errno:0;
}
static int pass_open(const char*path,struct fuse_file_info*fi){
	char full[1024];int r=backing(path,full,sizeof(full));
	if(r)return r;
	int fd=open(full,fi->flags);
	if(fd<0)return -errno;
	fi->fh=fd;return 0;
}
static int pass_create(const char*path,mode_t mode,struct fuse_file_info*fi){
	char full[1024];int r=backing(path,full,sizeof(full));
	if(r)return r;
	int fd=open(full,fi->flags|O_CREAT,mode);
	if(fd<0)return -errno;
	fi->fh=fd;return 0;
}
static int pass_release(const char*path,struct fuse_file_info*fi){
	(void)path;return close((int)fi->fh)<0?-errno:0;
}
static int pass_read(const char*path,char*buf,size_t size,off_t off,struct fuse_file_info*fi){
	(void)path;ssize_t r=pread((int)fi->fh,buf,size,off);return r<0?-errno:(int)r;
}
static int pass_write(const char*path,const char*buf,size_t size,off_t off,struct fuse_file_info*fi){
	(void)path;ssize_t r=pwrite((int)fi->fh,buf,size,off);return r<0?-errno:(int)r;
}
static int pass_fsync(const char*path,int data,struct fuse_file_info*fi){
	(void)path;(void)data;return fsync((int)fi->fh)<0?-errno:0;
}
static int pass_truncate(const char*path,off_t size,struct fuse_file_info*fi){
	char full[1024];int r=backing(path,full,sizeof(full));
	if(r)return r;
	return (fi?ftruncate((int)fi->fh,size):truncate(full,size))<0?-errno:0;
}
static int pass_chmod(const char*path,mode_t mode,struct fuse_file_info*fi){
	char full[1024];int r=backing(path,full,sizeof(full));
	if(r)return r;
	return (fi?fchmod((int)fi->fh,mode):chmod(full,mode))<0?-errno:0;
}
static int pass_chown(const char*path,uid_t uid,gid_t gid,struct fuse_file_info*fi){
	char full[1024];int r=backing(path,full,sizeof(full));
	if(r)return r;
	return (fi?fchown((int)fi->fh,uid,gid):chown(full,uid,gid))<0?-errno:0;
}
static int pass_mkdir(const char*path,mode_t mode){
	char full[1024];int r=backing(path,full,sizeof(full));
	return r?r:(mkdir(full,mode)<0?-errno:0);
}
static int pass_unlink(const char*path){
	char full[1024];int r=backing(path,full,sizeof(full));
	return r?r:(unlink(full)<0?-errno:0);
}
static int pass_rmdir(const char*path){
	char full[1024];int r=backing(path,full,sizeof(full));
	return r?r:(rmdir(full)<0?-errno:0);
}
static int pass_rename(const char*from,const char*to,unsigned flags){
	char a[1024],b[1024];int r=backing(from,a,sizeof(a));
	if(flags)return -EINVAL;
	if(!r)r=backing(to,b,sizeof(b));
	return r?r:(rename(a,b)<0?-errno:0);
}
static int pass_opendir(const char*path,struct fuse_file_info*fi){
	return pass_open(path,fi);
}
static int pass_readdir(const char*path,void*buf,fuse_fill_dir_t fill,off_t off,
	struct fuse_file_info*fi,enum fuse_readdir_flags flags
){
	struct dirent64{uint64_t ino;int64_t off;uint16_t reclen;uint8_t type;char name[];};
	char data[1024];
	ssize_t used;
	(void)path;(void)off;(void)flags;
	if(lseek((int)fi->fh,0,SEEK_SET)<0)return -errno;
	while((used=getdents64((int)fi->fh,data,sizeof(data)))>0){
		for(size_t pos=0;pos<(size_t)used;){
			struct dirent64*entry=(void*)(data+pos);
			struct stat st={.st_ino=entry->ino,.st_mode=entry->type<<12};
			if(!entry->reclen||entry->reclen>(size_t)used-pos)return -EIO;
			if(fill(buf,entry->name,&st,0,0))return 0;
			pos+=entry->reclen;
		}
	}
	return used<0?-errno:0;
}
static int pass_releasedir(const char*path,struct fuse_file_info*fi){
	return pass_release(path,fi);
}
static int pass_statfs(const char*path,struct statvfs*out){
	char full[1024];struct statfs st;int r=backing(path,full,sizeof(full));
	if(r)return r;
	if(statfs(full,&st)<0)return -errno;
	*out=(struct statvfs){.f_bsize=st.f_bsize,.f_frsize=st.f_frsize,.f_blocks=st.f_blocks,
		.f_bfree=st.f_bfree,.f_bavail=st.f_bavail,.f_files=st.f_files,.f_ffree=st.f_ffree,.f_namemax=st.f_namelen};
	return 0;
}
static const struct fuse_operations pass_ops={
	.getattr=pass_getattr,.open=pass_open,.create=pass_create,.release=pass_release,
	.read=pass_read,.write=pass_write,.fsync=pass_fsync,.truncate=pass_truncate,
	.chmod=pass_chmod,.chown=pass_chown,.mkdir=pass_mkdir,
	.unlink=pass_unlink,.rmdir=pass_rmdir,.rename=pass_rename,.opendir=pass_opendir,
	.readdir=pass_readdir,.releasedir=pass_releasedir,.statfs=pass_statfs,
};
int main(int argc,char**argv){
	if(argc<3){fprintf(stderr,"Usage: fuse-passthrough BACKING MOUNTPOINT [-f] [-o options]\n");return 2;}
	char*root=argv[1];argv[1]=argv[0];
	return fuse_main(argc-1,argv+1,&pass_ops,root);
}
