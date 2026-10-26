/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define FUSE_USE_VERSION 31
#include<fuse3/fuse.h>
#include<errno.h>
#include<fcntl.h>
#include<string.h>

static const char hello[]="Hello from FUSE!\n";
static int hello_getattr(const char*path,struct stat*st,struct fuse_file_info*fi){
	(void)fi;memset(st,0,sizeof(*st));
	if(!strcmp(path,"/")){st->st_mode=S_IFDIR|0755;st->st_nlink=2;return 0;}
	if(strcmp(path,"/hello"))return -ENOENT;
	st->st_mode=S_IFREG|0444;st->st_nlink=1;st->st_size=sizeof(hello)-1;
	return 0;
}
static int hello_readdir(const char*path,void*buf,fuse_fill_dir_t fill,off_t off,
	struct fuse_file_info*fi,enum fuse_readdir_flags flags
){
	(void)off;(void)fi;(void)flags;
	if(strcmp(path,"/"))return -ENOENT;
	fill(buf,".",NULL,0,0);fill(buf,"..",NULL,0,0);fill(buf,"hello",NULL,0,0);
	return 0;
}
static int hello_open(const char*path,struct fuse_file_info*fi){
	if(strcmp(path,"/hello"))return -ENOENT;
	return (fi->flags&O_ACCMODE)==O_RDONLY?0:-EACCES;
}
static int hello_read(const char*path,char*buf,size_t size,off_t off,struct fuse_file_info*fi){
	(void)fi;
	if(strcmp(path,"/hello"))return -ENOENT;
	if(off<0)return -EINVAL;
	if((size_t)off>=sizeof(hello)-1)return 0;
	if(size>sizeof(hello)-1-off)size=sizeof(hello)-1-off;
	memcpy(buf,hello+off,size);
	return size;
}
const struct fuse_operations fuse_hello_ops={.getattr=hello_getattr,.readdir=hello_readdir,.read=hello_read,.open=hello_open};
