/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef UEFI_INITRAMFS_TEST_H
#define UEFI_INITRAMFS_TEST_H
#include<sys/stat.h>
#include<sys/sysmacros.h>
#include<compress.h>
#define FILESYSTEM_H
#define HAVE_file
#define FILE_PATH_MAX 1024
#define FILE_NAME_MAX 256
enum{FILE_REGULAR,FILE_FOLDER,FILE_SYMLINK,FILE_CHAR,FILE_BLOCK};
enum{FILE_READ=1,FILE_RW=3,FILE_DIR=16};
typedef struct file{unsigned type;void*fs;}file;
static file unpack_root={FILE_FOLDER,NULL},unpack_file={0,NULL};
static unsigned extracted;
static uint8_t extracted_data[16];
#define INITDATA_CMDLINE 0x10000003
static void cmdline_apply_lines(const char*text,size_t length,
	const char*prefix,int type){
	(void)text;(void)length;(void)prefix;(void)type;
}
static file*file_ref(file*f){return f;}
static void file_unref(file*f){(void)f;}
static int file_open(file*p,file**out,const char*name,int flags){(void)p;(void)out;(void)name;(void)flags;return ENOENT;}
static int file_lookup(file*p,file**out,const char*name,int flags){return file_open(p,out,name,flags);}
static int file_create(file*p,file**out,const char*name,int flags,mode_t mode){
	(void)p;(void)mode;assert(!strcmp(name,"test")&&flags==FILE_RW);
	*out=&unpack_file;extracted++;return 0;
}
static int file_write(file*f,const void*p,size_t n,size_t*wrote){
	(void)f;assert(n==8);memcpy(extracted_data,p,n);*wrote=n;return 0;
}
static int file_chown(file*f,uid_t uid,gid_t gid){(void)f;(void)uid;(void)gid;return 0;}
static int file_chmod(file*f,mode_t mode){(void)f;(void)mode;return 0;}
static int file_remove(file*f){(void)f;return ENOTSUP;}
static int file_symlink(file*p,file**out,const char*n,const char*t){(void)p;(void)out;(void)n;(void)t;return ENOTSUP;}
static int file_mknod(file*p,file**out,const char*n,int t,mode_t mode,dev_t dev){
	(void)p;(void)out;(void)n;(void)t;(void)mode;(void)dev;return ENOTSUP;
}
static file*filesystem_get_root(void){return &unpack_root;}
#define readable_float readable_int
#define REGISTER_EARLY_CMDLINE(n) static const struct cmdline_handler test_cmdline_##n=
#include "../kernel/fs/cpio/core.c"
#undef TAG
#include "../kernel/fs/cpio/parser.c"
#undef TAG
#include "../kernel/fs/cpio/ascii.c"
#include "../kernel/fs/cpio/newc.c"
#include "../kernel/fs/cpio/bootconfig.c"
#include "../kernel/fs/cpio/initramfs.c"
#undef TAG
compressor*compressor_get_by_format(const void*p,size_t n){(void)p;(void)n;return NULL;}
const char*compressor_name(const compressor*c){(void)c;return "unsupported";}
int compressor_options_init(const compressor*c,compressor_options*opts){(void)c;(void)opts;return ENOTSUP;}
int compressor_stream_open(compressor*c,compressor_operation op,const compressor_options*o,compressor_stream**out){
	(void)c;(void)op;(void)o;(void)out;return ENOTSUP;
}
int compressor_stream_process(compressor_stream*s,compressor_io*io,compressor_step*step){(void)s;(void)io;(void)step;return ENOTSUP;}
int compressor_stream_finish(compressor_stream*s,compressor_io*io,compressor_step*step){(void)s;(void)io;(void)step;return ENOTSUP;}
void compressor_stream_close(compressor_stream*s){(void)s;}
static size_t archive_entry(uint8_t*out,const char*name,const char*data,size_t size){
	char header[111];
	int n=snprintf(header,sizeof(header),"070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
		1,S_IFREG|0644,0,0,1,0,(unsigned)size,0,0,0,0,(unsigned)strlen(name)+1,0);
	assert(n==110);memcpy(out,header,110);strcpy((char*)out+110,name);
	size_t offset=round_up(110+strlen(name)+1,4);
	if(size)memcpy(out+offset,data,size);
	return round_up(offset+size,4);
}
#endif
