/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel internal filesystem
 *
 * A read only tree built out of objects linked into the kernel image by
 * kernel/fs/kifs/builtin.S. It is what the root filesystem is before any
 * real storage driver exists, and it is where the init binary lives.
 *
 * The layout is a flat table of absolute paths. Lookups rebuild the path of
 * the parent and match against it, which keeps the driver stateless: a file
 * handle only ever carries a pointer to its table entry.
 *
 */

#define TAG "kifs"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>

// objects embedded by kernel/fs/kifs/builtin.S
extern const char fs_kifs_object_esysmgr_data[];
extern const uint64_t fs_kifs_object_esysmgr_len;
extern const char fs_kifs_object_libyaml_data[];
extern const uint64_t fs_kifs_object_libyaml_len;
extern const char fs_kifs_object_libcjson_data[];
extern const uint64_t fs_kifs_object_libcjson_len;
extern const char fs_kifs_object_unit_getty_data[];
extern const uint64_t fs_kifs_object_unit_getty_len;
extern const char fs_kifs_object_unit_ktest_data[];
extern const uint64_t fs_kifs_object_unit_ktest_len;
extern const char fs_kifs_object_unit_ktest_run_data[];
extern const uint64_t fs_kifs_object_unit_ktest_run_len;
extern const char fs_kifs_object_ktest_data[];
extern const uint64_t fs_kifs_object_ktest_len;
extern const char fs_kifs_object_ktools_data[];
extern const uint64_t fs_kifs_object_ktools_len;
extern const char fs_kifs_object_sh_data[];
extern const uint64_t fs_kifs_object_sh_len;
extern const char fs_kifs_object_toolbox_data[];
extern const uint64_t fs_kifs_object_toolbox_len;
extern const char fs_kifs_object_ldso_data[];
extern const uint64_t fs_kifs_object_ldso_len;
extern const char fs_kifs_object_libc_data[];
extern const uint64_t fs_kifs_object_libc_len;

typedef struct kifs_node kifs_node;
struct kifs_node{
	// absolute path, "/" for the root
	const char*path;
	file_type type;
	const void*data;
	// pointer to the length symbol, resolved at run time
	const uint64_t*len;
	mode_t mode;
};

#define KIFS_DIR_MODE  (S_IRUSR|S_IXUSR|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH)
#define KIFS_EXEC_MODE (S_IRUSR|S_IXUSR|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH)
#define KIFS_FILE_MODE (S_IRUSR|S_IWUSR|S_IRGRP|S_IROTH)
#define KIFS_TOOL(_name) \
	{"/usr/bin/"_name,FILE_NORMAL,fs_kifs_object_toolbox_data,&fs_kifs_object_toolbox_len,KIFS_EXEC_MODE}
#define KIFS_KTOOL(_name) \
	{"/usr/bin/"_name,FILE_SYMLINK,kifs_ktool_target,&kifs_ktool_target_len,0777}
#define KIFS_LINK(_path,_target) \
	{_path,FILE_SYMLINK,_target,&_target##_len,0777}

static const char kifs_passwd[]="root::0:0:root:/:/bin/sh\n";
static const uint64_t kifs_passwd_len=sizeof(kifs_passwd)-1;
static const char kifs_issue[]="\\s \\r (\\n)\n\n";
static const uint64_t kifs_issue_len=sizeof(kifs_issue)-1;
static const char kifs_ktool_target[]="ktools";
static const uint64_t kifs_ktool_target_len=sizeof(kifs_ktool_target)-1;
static const char kifs_toolbox[]="toolbox";
static const uint64_t kifs_toolbox_len=sizeof(kifs_toolbox)-1;
// every program is in /usr/bin and every library in /usr/lib; the old places lead there
static const char kifs_usr_bin[]="usr/bin";
static const uint64_t kifs_usr_bin_len=sizeof(kifs_usr_bin)-1;
static const char kifs_usr_lib[]="usr/lib";
static const uint64_t kifs_usr_lib_len=sizeof(kifs_usr_lib)-1;
static const char kifs_bin[]="bin";
static const uint64_t kifs_bin_len=sizeof(kifs_bin)-1;

static const kifs_node kifs_nodes[]={
	{"/",            FILE_FOLDER, NULL,                     NULL,                      KIFS_DIR_MODE },
	KIFS_LINK("/bin",kifs_usr_bin),
	KIFS_LINK("/sbin",kifs_usr_bin),
	KIFS_LINK("/lib",kifs_usr_lib),
	{"/usr",         FILE_FOLDER, NULL,                     NULL,                      KIFS_DIR_MODE },
	{"/usr/bin",     FILE_FOLDER, NULL,                     NULL,                      KIFS_DIR_MODE },
	KIFS_LINK("/usr/sbin",kifs_bin),
	{"/usr/lib",     FILE_FOLDER, NULL,                     NULL,                      KIFS_DIR_MODE },
	/* Static mount points needed before a writable initramfs is available. */
	{"/proc",         FILE_FOLDER, NULL,                     NULL,                      KIFS_DIR_MODE },
	{"/sys",          FILE_FOLDER, NULL,                     NULL,                      KIFS_DIR_MODE },
	{"/usr/bin/esysmgr",FILE_NORMAL,fs_kifs_object_esysmgr_data,&fs_kifs_object_esysmgr_len,KIFS_EXEC_MODE},
	{"/usr/bin/ktest",FILE_NORMAL,fs_kifs_object_ktest_data,&fs_kifs_object_ktest_len,KIFS_EXEC_MODE},
	{"/usr/bin/ktools",FILE_NORMAL,fs_kifs_object_ktools_data,&fs_kifs_object_ktools_len,KIFS_EXEC_MODE},
	KIFS_KTOOL("eeprog"),
	KIFS_KTOOL("flash_erase"),
	KIFS_KTOOL("flash_eraseall"),
	KIFS_KTOOL("flashcp"),
	KIFS_KTOOL("gpio-event-mon"),
	KIFS_KTOOL("gpio-hammer"),
	KIFS_KTOOL("gpio-watch"),
	KIFS_KTOOL("gpiodetect"),
	KIFS_KTOOL("gpioget"),
	KIFS_KTOOL("gpioinfo"),
	KIFS_KTOOL("gpiomon"),
	KIFS_KTOOL("gpionotify"),
	KIFS_KTOOL("gpioset"),
	KIFS_KTOOL("i2cdetect"),
	KIFS_KTOOL("i2cdump"),
	KIFS_KTOOL("i2cget"),
	KIFS_KTOOL("i2cset"),
	KIFS_KTOOL("i2ctransfer"),
	KIFS_KTOOL("lsgpio"),
	KIFS_KTOOL("lsmtd"),
	KIFS_KTOOL("lspci"),
	KIFS_KTOOL("lsusb"),
	KIFS_KTOOL("mtd_debug"),
	KIFS_KTOOL("mtdinfo"),
	KIFS_KTOOL("mtdpart"),
	KIFS_KTOOL("pcilmr"),
	KIFS_KTOOL("setpci"),
	KIFS_KTOOL("usb-devices"),
	KIFS_KTOOL("usbhid-dump"),
	KIFS_KTOOL("usbreset"),
	{"/usr/bin/sh",  FILE_NORMAL, fs_kifs_object_sh_data,   &fs_kifs_object_sh_len,   KIFS_EXEC_MODE},
	{"/usr/bin/toolbox",FILE_NORMAL,fs_kifs_object_toolbox_data,&fs_kifs_object_toolbox_len,KIFS_EXEC_MODE},
	KIFS_LINK("/usr/bin/getty",kifs_toolbox),
	KIFS_TOOL("arch"),
	KIFS_TOOL("base64"),
	KIFS_TOOL("basename"),
	KIFS_TOOL("cat"),
	KIFS_TOOL("clear"),
	KIFS_TOOL("cmp"),
	KIFS_TOOL("comm"),
	KIFS_TOOL("cp"),
	KIFS_TOOL("crc32"),
	KIFS_TOOL("cut"),
	KIFS_TOOL("df"),
	KIFS_TOOL("dirname"),
	KIFS_TOOL("echo"),
	KIFS_TOOL("env"),
	KIFS_TOOL("false"),
	KIFS_TOOL("grep"),
	KIFS_TOOL("head"),
	KIFS_TOOL("kill"),
	KIFS_TOOL("killall"),
	KIFS_TOOL("ln"),
	KIFS_TOOL("login"),
	KIFS_TOOL("ls"),
	KIFS_TOOL("mkdir"),
	KIFS_TOOL("mktemp"),
	KIFS_TOOL("mknod"),
	KIFS_TOOL("mount"),
	KIFS_TOOL("mountpoint"),
	KIFS_TOOL("mv"),
	KIFS_TOOL("nl"),
	KIFS_TOOL("nohup"),
	KIFS_TOOL("pidof"),
	KIFS_TOOL("printf"),
	KIFS_TOOL("printenv"),
	KIFS_TOOL("ps"),
	KIFS_TOOL("pwd"),
	KIFS_TOOL("readlink"),
	KIFS_TOOL("rev"),
	KIFS_TOOL("rm"),
	KIFS_TOOL("rmdir"),
	KIFS_TOOL("seq"),
	KIFS_TOOL("setsid"),
	KIFS_TOOL("sleep"),
	KIFS_TOOL("stat"),
	KIFS_TOOL("tail"),
	KIFS_TOOL("tee"),
	KIFS_TOOL("test"),
	KIFS_TOOL("["),
	KIFS_TOOL("touch"),
	KIFS_TOOL("tr"),
	KIFS_TOOL("truncate"),
	KIFS_TOOL("true"),
	KIFS_TOOL("umount"),
	KIFS_TOOL("uname"),
	KIFS_TOOL("uniq"),
	KIFS_TOOL("unlink"),
	KIFS_TOOL("usleep"),
	KIFS_TOOL("wc"),
	KIFS_TOOL("which"),
	KIFS_TOOL("yes"),
	{"/dev",         FILE_FOLDER, NULL,                     NULL,                      KIFS_DIR_MODE },
	{"/etc",         FILE_FOLDER, NULL,                     NULL,                      KIFS_DIR_MODE },
	{"/etc/issue",   FILE_NORMAL, kifs_issue,               &kifs_issue_len,           KIFS_FILE_MODE},
	{"/etc/passwd",  FILE_NORMAL, kifs_passwd,              &kifs_passwd_len,          KIFS_FILE_MODE},
	{"/usr/lib/ld.so",FILE_NORMAL,fs_kifs_object_ldso_data, &fs_kifs_object_ldso_len,  KIFS_EXEC_MODE},
	{"/usr/lib/libc.so",FILE_NORMAL,fs_kifs_object_libc_data,&fs_kifs_object_libc_len, KIFS_EXEC_MODE},
	{"/usr/lib/libyaml.so",FILE_NORMAL,fs_kifs_object_libyaml_data,&fs_kifs_object_libyaml_len,KIFS_EXEC_MODE},
	{"/usr/lib/libcjson.so",FILE_NORMAL,fs_kifs_object_libcjson_data,&fs_kifs_object_libcjson_len,KIFS_EXEC_MODE},
	{"/usr/lib/esysmgr",FILE_FOLDER,NULL,                     NULL,                      KIFS_DIR_MODE },
	{"/usr/lib/esysmgr/units",FILE_FOLDER,NULL,               NULL,                      KIFS_DIR_MODE },
	{"/usr/lib/esysmgr/units/getty.yaml",FILE_NORMAL,fs_kifs_object_unit_getty_data,&fs_kifs_object_unit_getty_len,KIFS_FILE_MODE},
	{"/usr/lib/esysmgr/units/ktest.yaml",FILE_NORMAL,fs_kifs_object_unit_ktest_data,&fs_kifs_object_unit_ktest_len,KIFS_FILE_MODE},
	{"/usr/lib/esysmgr/units/ktest-run.yaml",FILE_NORMAL,
		fs_kifs_object_unit_ktest_run_data,&fs_kifs_object_unit_ktest_run_len,KIFS_FILE_MODE},
};

static size_t node_size(const kifs_node*n){
	if(!n||!n->len)return 0;
	return (size_t)*n->len;
}

// join the path of parent with one component, both without a trailing slash
static int build_path(file*parent,const char*name,char*out,size_t len){
	size_t l;
	if(unlikely(!file_get_path(parent,out,len)))RET(EINVAL);
	l=strnlen(out,len);
	if(l>0&&out[l-1]!='/'){
		if(unlikely(l+1>=len))RET(ENAMETOOLONG);
		out[l++]='/',out[l]=0;
	}
	if(unlikely(strlcat(out,name,len)>=len))RET(ENAMETOOLONG);
	return 0;
}

static const kifs_node*node_by_path(const char*path){
	size_t i;
	for(i=0;i<ARRAYLEN(kifs_nodes);i++)
		if(strcmp(kifs_nodes[i].path,path)==0)
			return &kifs_nodes[i];
	return NULL;
}

/*
 * Is child a direct entry of folder? Both are absolute paths and folder
 * never has a trailing separator unless it is the root itself.
 */
static bool is_direct_child(const char*folder,const char*child){
	size_t l=strlen(folder);
	if(strcmp(folder,"/")==0)
		return child[0]=='/'&&child[1]&&!strchr(child+1,'/');
	if(strncmp(child,folder,l)!=0)return false;
	if(child[l]!='/'||!child[l+1])return false;
	return strchr(child+l+1,'/')==NULL;
}

static int kifs_open(file*parent,file**out,const char*name,file_flag flag){
	file*fo;
	const kifs_node*node;
	char path[FILE_PATH_MAX];
	if(unlikely(!parent||!out||!name))RET(EINVAL);
	// nothing here can ever be written to
	if(unlikely(has_bit(flag,FILE_WRITE)))RET(EROFS);
	CHKRET(build_path(parent,name,path,sizeof(path)));
	if(unlikely(!(node=node_by_path(path))))RET(ENOENT);
	if(unlikely(!(fo=file_new_child(parent,name,node->type))))RET(ENOMEM);
	fo->mode=node->mode;
	fo->ino=(uint64_t)(node-kifs_nodes)+1;
	// the table lives in the kernel image, so there is nothing to release
	fo->userdata=(void*)node;
	*out=fo;
	return 0;
}

static int kifs_close(file*fo){
	if(unlikely(!fo))RET(EINVAL);
	fo->userdata=NULL;
	return 0;
}

static int kifs_readlink(file*fo,char*target,size_t len,size_t*used){
	const kifs_node*node;
	size_t size;
	if(unlikely(!fo||!target||!used))RET(EINVAL);
	if(unlikely(!(node=fo->userdata)))RET(EBADF);
	if(unlikely(node->type!=FILE_SYMLINK))RET(EINVAL);
	size=node_size(node);
	if(unlikely(size>len))RET(ENAMETOOLONG);
	memcpy(target,node->data,size);
	*used=size;
	return 0;
}

static int kifs_read(file*fo,void*buff,size_t to_read,size_t*reads){
	size_t size,left;
	const kifs_node*node;
	if(unlikely(!fo||!buff||!reads))RET(EINVAL);
	if(unlikely(!(node=fo->userdata)))RET(EBADF);
	if(unlikely(node->type!=FILE_NORMAL))RET(EISDIR);
	if(unlikely(fo->pos<0))RET(EINVAL);
	size=node_size(node);
	// reading at or past the end is an end of file, not an error
	if((size_t)fo->pos>=size){
		*reads=0;
		return 0;
	}
	left=size-(size_t)fo->pos;
	if(to_read>left)to_read=left;
	memcpy(buff,(const char*)node->data+fo->pos,to_read);
	fo->pos+=to_read;
	*reads=to_read;
	return 0;
}

static int kifs_get_size(file*fo,size_t*size){
	const kifs_node*node;
	if(unlikely(!fo||!size))RET(EINVAL);
	if(unlikely(!(node=fo->userdata)))RET(EBADF);
	*size=node_size(node);
	return 0;
}

static int kifs_readdir(file*fo,size_t index,char*name,size_t len){
	size_t i,n=0;
	const kifs_node*node;
	const char*child;
	if(unlikely(!fo||!name))RET(EINVAL);
	if(unlikely(!(node=fo->userdata)))RET(EBADF);
	if(unlikely(node->type!=FILE_FOLDER))RET(ENOTDIR);
	for(i=0;i<ARRAYLEN(kifs_nodes);i++){
		child=kifs_nodes[i].path;
		if(!is_direct_child(node->path,child))continue;
		if(n++!=index)continue;
		// hand back the last component only
		child=strrchr(child,'/')+1;
		if(unlikely(strlcpy(name,child,len)>=len))RET(ENAMETOOLONG);
		return 0;
	}
	RET(ENOENT);
}

/*
 * The objects are already linked into the kernel image, so a mapping is just
 * their address. Nothing is copied and nothing has to be released.
 */
static int kifs_map(file*fo,uintptr_t*addr,off_t off,size_t len,file_flag flag){
	size_t size;
	const kifs_node*node;
	if(unlikely(!fo||!addr))RET(EINVAL);
	if(unlikely(has_bit(flag,FILE_WRITE)))RET(EROFS);
	if(unlikely(!(node=fo->userdata)))RET(EBADF);
	if(unlikely(node->type!=FILE_NORMAL))RET(EISDIR);
	size=node_size(node);
	if(unlikely(off<0||(size_t)off>size))RET(EINVAL);
	if(unlikely(len>size-(size_t)off))RET(EINVAL);
	*addr=(uintptr_t)node->data+off;
	return 0;
}

static int kifs_statfs(filesystem*fs,struct statfs*st){
	size_t i,bytes=0;
	(void)fs;
	if(unlikely(!st))RET(EINVAL);
	for(i=0;i<ARRAYLEN(kifs_nodes);i++)bytes+=node_size(&kifs_nodes[i]);
	st->f_type=0x42494746;
	st->f_bsize=PAGE_SIZE;
	st->f_frsize=PAGE_SIZE;
	st->f_blocks=round_up(bytes,PAGE_SIZE)/PAGE_SIZE;
	st->f_files=ARRAYLEN(kifs_nodes);
	st->f_namelen=FILE_NAME_MAX-1;
	st->f_flags=ST_RDONLY;
	return 0;
}

static fs_driver kifs_driver={
	.name="kifs",
	.sign=0x42494746,
	.fs_statfs=kifs_statfs,
	.fs_open=kifs_open,
	.fs_readlink=kifs_readlink,
	.fs_close=kifs_close,
	.fs_read=kifs_read,
	.fs_readdir=kifs_readdir,
	.fs_get_size=kifs_get_size,
	.fs_map=kifs_map,
};
REGISTER_FILESYSTEM_DRIVER(kifs_driver);

int kifs_init(void){
	int r;
	file*root;
	const kifs_node*node;
	if(unlikely(!(root=filesystem_get_root())))RET(ENOENT);
	if(unlikely((r=filesystem_mount(root,"kifs","kifs",NULL,NULL))!=0))RET(r);
	/*
	 * The mounted root is the one folder no lookup ever produces, so it
	 * needs its table entry attached by hand. Without it readdir on / has
	 * nothing to work from.
	 */
	if(unlikely(!(node=node_by_path("/")))){
		filesystem_replace_root(root);
		RET(ENOENT);
	}
	root->userdata=(void*)node;
	root->mode=node->mode;
	root->ino=(uint64_t)(node-kifs_nodes)+1;
	log_info(
		"kifs: /usr/bin/esysmgr %"FMT_U64", /usr/bin/ktest %"FMT_U64" bytes",
		fs_kifs_object_esysmgr_len,fs_kifs_object_ktest_len
	);
	return 0;
}
