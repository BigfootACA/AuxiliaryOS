/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kifs-cpio-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../fs/kifs/kifs-source.h"

#define IMAGE_CAPACITY 8192U
#define HEADER_SIZE 110U
#define ALIGN 4U

typedef struct image{
	uint8_t data[IMAGE_CAPACITY];
	size_t len;
	bool valid;
}image;

static void field(uint8_t*out,uint32_t value){
	static const char hex[]="0123456789abcdef";
	for(int i=7;i>=0;i--){
		out[i]=hex[value&0xf];
		value>>=4;
	}
}

static void set_owner(image*image,const char*name,uint32_t uid,uint32_t gid){
	uint8_t*match=image->data;
	size_t remaining=image->len;
	size_t name_len=strlen(name)+1;
	while((match=memmem(match,remaining,name,name_len))){
		if(match>=image->data+HEADER_SIZE){
			field(match-HEADER_SIZE+22,uid);
			field(match-HEADER_SIZE+30,gid);
		}
		match+=name_len;
		remaining=(size_t)(image->data+image->len-match);
	}
}

static void align_image(image*image){
	while(image->len%ALIGN)image->data[image->len++]=0;
}

static void add(image*image,const char*name,uint32_t mode,
	const void*data,size_t size
){
	uint8_t*header;
	size_t name_size=strlen(name)+1;
	if(!image->valid)return;
	if(image->len+HEADER_SIZE+name_size+size+(ALIGN*2)>IMAGE_CAPACITY){
		image->valid=false;
		return;
	}
	header=image->data+image->len;
	memset(header,'0',HEADER_SIZE);
	memcpy(header,"070701",6);
	field(header+6,1);
	field(header+14,mode);
	field(header+38,1);
	field(header+54,size);
	field(header+94,name_size);
	image->len+=HEADER_SIZE;
	memcpy(image->data+image->len,name,name_size);
	image->len+=name_size;
	align_image(image);
	if(size){
		memcpy(image->data+image->len,data,size);
		image->len+=size;
	}
	align_image(image);
}

static void trailer(image*image){
	add(image,"TRAILER!!!",0,NULL,0);
}

static int build_full(image*image){
	static const char tool[]="tool\n";
	static const char replacement[]="new\n";
	static const char mode_data[]="mode\n";
	memzero(image,sizeof(*image));
	image->valid=true;
	add(image,".",S_IFDIR|0755,NULL,0);
	add(image,"./userspace",S_IFDIR|0755,NULL,0);
	add(image,"./userspace/bin",S_IFDIR|0755,NULL,0);
	add(image,"./userspace/bin/tool",S_IFREG|0755,
		tool,sizeof(tool)-1);
	add(image,"./userspace/etc",S_IFDIR|0750,NULL,0);
	add(image,"./userspace/etc/mode",S_IFREG|0640,
		mode_data,sizeof(mode_data)-1);
	add(image,"./userspace/link",S_IFLNK|0777,"bin/tool",8);
	add(image,"./userspace/bin/tool",S_IFREG|0701,
		replacement,sizeof(replacement)-1);
	set_owner(image,"./userspace/bin/tool",1000,1001);
	trailer(image);
	return image->valid?0:E2BIG;
}

static int full_archive(void){
	static const char expected[]="new\n";
	static image image;
	const kifs_node*node;
	kifs_cpio*cpio=NULL;
	int r;
	if((r=build_full(&image)))return r;
	if((r=kifs_cpio_create(image.data,image.len,"/userspace",&cpio)))
		return r;
	if(kifs_cpio_count(cpio)!=6)r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/bin/tool")))r=ENOENT;
	else if(node->type!=FILE_NORMAL||node->mode!=0701||
		node->uid!=1000||node->gid!=1001||
		kifs_node_size(node)!=sizeof(expected)-1||
		memcmp(node->data,expected,sizeof(expected)-1))r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/etc/mode"))||
		node->mode!=0640)r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/link"))||
		node->type!=FILE_SYMLINK||kifs_node_size(node)!=8||
		memcmp(node->data,"bin/tool",8))r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/bin"))||
		node->type!=FILE_FOLDER||node->mode!=0755)r=EIO;
	else if(!(node=kifs_cpio_at(cpio,0))||
		strcmp(kifs_cpio_at(cpio,0)->path,"/"))r=EIO;
	kifs_cpio_destroy(cpio);
	return r;
}

static int selected_root(void){
	static image image;
	kifs_cpio*cpio=NULL;
	int r;
	if((r=build_full(&image)))return r;
	if((r=kifs_cpio_create(image.data,image.len,"/",&cpio)))return r;
	if(kifs_cpio_count(cpio)!=7||!kifs_cpio_lookup(cpio,"/userspace/bin/tool")||
		kifs_cpio_lookup(cpio,"/bin/tool"))r=EIO;
	kifs_cpio_destroy(cpio);
	if(r)return r;
	if(kifs_cpio_create(image.data,image.len,"/missing",&cpio)!=ENOENT)r=EIO;
	if(cpio)r=EIO;
	return r;
}

static int malformed_archive(void){
	static image image,damaged;
	kifs_cpio*cpio=NULL;
	int r;
	if((r=build_full(&image)))return r;
	if(kifs_cpio_create(image.data,HEADER_SIZE-1,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	damaged=image;
	damaged.data[0]='x';
	if(kifs_cpio_create(damaged.data,damaged.len,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	damaged=image;
	memcpy(damaged.data+14,"zzzzzzzz",8);
	if(kifs_cpio_create(damaged.data,damaged.len,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	damaged=image;
	memcpy(damaged.data+94,"00000000",8);
	if(kifs_cpio_create(damaged.data,damaged.len,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	damaged=image;
	damaged.data[HEADER_SIZE]=0;
	if(kifs_cpio_create(damaged.data,damaged.len,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	damaged=image;
	if(kifs_cpio_create(damaged.data,damaged.len-1,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	if(kifs_cpio_create(damaged.data,damaged.len,"../escape",&cpio)!=EINVAL)
		return EIO;
	return 0;
}

static int verified_boot_tail(void){
	static image image;
	kifs_cpio*cpio=NULL;
	size_t end;
	int r;
	if((r=build_full(&image)))return r;
	end=image.len;
	if(end+36U>IMAGE_CAPACITY)return EIO;
	memcpy(image.data+end,"AVB0",4);
	memzero(image.data+end+4,32);
	if((r=kifs_cpio_create(image.data,end+36U,"/userspace",&cpio)))return r;
	if(kifs_cpio_count(cpio)!=6||!kifs_cpio_lookup(cpio,"/bin/tool"))r=EIO;
	kifs_cpio_destroy(cpio);
	if(r)return r;
	/* zeros may pad the archive before the footer */
	memzero(image.data+end,24);
	memcpy(image.data+end+24,"AVB0",4);
	if((r=kifs_cpio_create(image.data,end+36U,"/userspace",&cpio)))return r;
	kifs_cpio_destroy(cpio);
	cpio=NULL;
	memcpy(image.data+end,"tail",4);
	if(kifs_cpio_create(image.data,end+36U,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	return 0;
}

/* A loader's own files come as a second archive behind the first. */
static int appended_archive(void){
	static const char keys[]="key\n",patch[]="patch\n";
	static image image;
	const kifs_node*node;
	kifs_cpio*cpio=NULL;
	size_t end;
	int r;
	if((r=build_full(&image)))return r;
	end=image.len;
	/* zeros may pad the first one, as an archiver's blocks do */
	image.len+=8;
	add(&image,"etc",S_IFDIR|0755,NULL,0);
	add(&image,"etc/keys",S_IFREG|0600,keys,sizeof(keys)-1);
	add(&image,"userspace/etc/mode",S_IFREG|0600,patch,sizeof(patch)-1);
	trailer(&image);
	if(!image.valid)return E2BIG;
	if((r=kifs_cpio_create(image.data,image.len,"/userspace",&cpio)))return r;
	/* outside the root: not there; inside it: the later one counts */
	if(kifs_cpio_count(cpio)!=6||kifs_cpio_lookup(cpio,"/etc/keys")||
		!kifs_cpio_lookup(cpio,"/bin/tool"))r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/etc/mode"))||node->mode!=0600||
		kifs_node_size(node)!=sizeof(patch)-1||
		memcmp(node->data,patch,sizeof(patch)-1))r=EIO;
	kifs_cpio_destroy(cpio);
	cpio=NULL;
	if(r)return r;
	/* the second one is checked like the first */
	if(kifs_cpio_create(image.data,image.len-1,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	memmove(image.data+end+7,image.data+end+8,image.len-end-8);
	if(kifs_cpio_create(image.data,image.len-1,"/userspace",&cpio)!=EBADMSG)
		return EIO;
	return 0;
}

/* As when unpacking: a directory stays, and only a directory may take the place of one. */
static int replaced_types(void){
	static const char data[]="x\n";
	static image image;
	const kifs_node*node;
	kifs_cpio*cpio=NULL;
	int r;
	if((r=build_full(&image)))return r;
	add(&image,"userspace/etc",S_IFREG|0644,data,sizeof(data)-1);
	add(&image,"userspace/bin",S_IFLNK|0777,"etc",3);
	add(&image,"userspace",S_IFLNK|0777,"other",5);
	add(&image,"userspace/link",S_IFDIR|0711,NULL,0);
	add(&image,"userspace/link",S_IFREG|0600,data,sizeof(data)-1);
	add(&image,"userspace/link/in",S_IFREG|0600,data,sizeof(data)-1);
	trailer(&image);
	if(!image.valid)return E2BIG;
	if((r=kifs_cpio_create(image.data,image.len,"/userspace",&cpio)))return r;
	if(kifs_cpio_count(cpio)!=7||!kifs_cpio_lookup(cpio,"/etc/mode")||
		!kifs_cpio_lookup(cpio,"/bin/tool")||!kifs_cpio_lookup(cpio,"/link/in"))r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/etc"))||node->type!=FILE_FOLDER||node->mode!=0750)r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/bin"))||node->type!=FILE_FOLDER)r=EIO;
	else if(!(node=kifs_cpio_at(cpio,0))||strcmp(node->path,"/")||node->type!=FILE_FOLDER)r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/link"))||node->type!=FILE_FOLDER||node->mode!=0711)r=EIO;
	kifs_cpio_destroy(cpio);
	return r;
}

/* The mount makes the nodes in this order. */
static bool parents_first(const kifs_cpio*cpio){
	for(size_t i=1;i<kifs_cpio_count(cpio);i++){
		const char*path=kifs_cpio_at(cpio,i)->path;
		size_t len=(size_t)(strrchr(path,'/')-path)?:1U,j=0;
		while(j<i&&(strncmp(kifs_cpio_at(cpio,j)->path,path,len)||kifs_cpio_at(cpio,j)->path[len]))j++;
		if(j==i)return false;
	}
	return true;
}

/* An archiver lists the directories on the way to its files, also those that are there already. */
static int repeated_directories(void){
	static const char data[]="x\n";
	static image image;
	const kifs_node*node;
	kifs_cpio*cpio=NULL;
	int r;
	if((r=build_full(&image)))return r;
	add(&image,"userspace",S_IFDIR|0711,NULL,0);
	add(&image,"userspace/etc",S_IFDIR|0700,NULL,0);
	add(&image,"userspace/etc/new",S_IFREG|0600,data,sizeof(data)-1);
	add(&image,"userspace/etc/mode",S_IFREG|0600,data,sizeof(data)-1);
	trailer(&image);
	if(!image.valid)return E2BIG;
	if((r=kifs_cpio_create(image.data,image.len,"/userspace",&cpio)))return r;
	if(kifs_cpio_count(cpio)!=7||!parents_first(cpio))r=EIO;
	else if(!(node=kifs_cpio_at(cpio,0))||strcmp(node->path,"/")||node->mode!=0711)r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/etc"))||node->mode!=0700)r=EIO;
	else if(!(node=kifs_cpio_lookup(cpio,"/etc/mode"))||node->mode!=0600)r=EIO;
	else if(!kifs_cpio_lookup(cpio,"/etc/new"))r=EIO;
	kifs_cpio_destroy(cpio);
	cpio=NULL;
	if(r)return r;
	/* the root may come last */
	memzero(&image,sizeof(image));
	image.valid=true;
	add(&image,"userspace/etc",S_IFDIR|0755,NULL,0);
	add(&image,"userspace/etc/new",S_IFREG|0600,data,sizeof(data)-1);
	add(&image,"userspace",S_IFDIR|0755,NULL,0);
	trailer(&image);
	if((r=kifs_cpio_create(image.data,image.len,"/userspace",&cpio)))return r;
	if(kifs_cpio_count(cpio)!=3||!parents_first(cpio)||strcmp(kifs_cpio_at(cpio,0)->path,"/"))r=EIO;
	kifs_cpio_destroy(cpio);
	return r;
}

static int missing_parents(void){
	static const char data[]="x\n";
	static image image;
	kifs_cpio*cpio=NULL;
	int r;
	if((r=build_full(&image)))return r;
	add(&image,"userspace/none/new",S_IFREG|0600,data,sizeof(data)-1);
	trailer(&image);
	if(!image.valid)return E2BIG;
	if(kifs_cpio_create(image.data,image.len,"/userspace",&cpio)!=EBADMSG)return EIO;
	if((r=build_full(&image)))return r;
	add(&image,"userspace/link/new",S_IFREG|0600,data,sizeof(data)-1);
	trailer(&image);
	if(!image.valid)return E2BIG;
	if(kifs_cpio_create(image.data,image.len,"/userspace",&cpio)!=EBADMSG)return EIO;
	return 0;
}

static int unsafe_and_unsupported(void){
	static const char data[]="x\n";
	static image image;
	kifs_cpio*cpio=NULL;
	memzero(&image,sizeof(image));
	image.valid=true;
	add(&image,".",S_IFDIR|0755,NULL,0);
	add(&image,"../escape",S_IFREG|0644,data,sizeof(data)-1);
	trailer(&image);
	if(kifs_cpio_create(image.data,image.len,"/",&cpio)!=EBADMSG)return EIO;
	memzero(&image,sizeof(image));
	image.valid=true;
	add(&image,".",S_IFDIR|0755,NULL,0);
	add(&image,"fifo",S_IFIFO|0644,NULL,0);
	trailer(&image);
	if(kifs_cpio_create(image.data,image.len,"/",&cpio)!=ENOTSUP)return EIO;
	return 0;
}

static int kifs_cpio_selftest(void){
	int r;
	if((r=full_archive()))return r;
	if((r=selected_root()))return r;
	if((r=malformed_archive()))return r;
	if((r=verified_boot_tail()))return r;
	if((r=appended_archive()))return r;
	if((r=replaced_types()))return r;
	if((r=repeated_directories()))return r;
	if((r=missing_parents()))return r;
	if((r=unsafe_and_unsupported()))return r;
	log_info("kifs cpio source self test passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(kifs_cpio,"kifs-cpio",
	"kifs ramdisk source, duplicate paths and malformed newc headers",
	kifs_cpio_selftest,SELFTEST_DEFAULT);
