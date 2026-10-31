/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "initramfs-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/cpio.h>
#include"../fixtures/initramfs-vectors.h"

#define IMAGE_CAPACITY 16384U

struct image{
	uint8_t*data;
	size_t len;
};

static void add(struct image*i,const uint8_t*data,size_t len){
	if(i->len+len>IMAGE_CAPACITY)return;
	memcpy(i->data+i->len,data,len);
	i->len+=len;
}

static void pad(struct image*i,size_t len){
	if(i->len+len>IMAGE_CAPACITY)return;
	memset(i->data+i->len,0,len);
	i->len+=len;
}

static file*new_root(void){
	filesystem*fs=filesystem_new();
	file*root=file_new();
	if(!fs||!root){
		if(fs)filesystem_unref(fs);
		if(root)file_unref(root);
		return NULL;
	}
	root->fs=fs;
	root->type=FILE_FOLDER;
	root->flags=FILE_READ;
	fs->anonymous=true;
	fs->drv=fs_driver_lookup("tmpfs");
	if(!fs->drv||fs->drv->fs_mount(fs,root)){
		file_unref(root);
		return NULL;
	}
	return root;
}

static bool expect_file(file*root,const char*name,const char*content){
	file*fo=NULL;
	char buff[64];
	size_t len=0;
	int r=file_open(root,&fo,name,FILE_READ);
	if(r)return false;
	r=file_read(fo,buff,sizeof(buff),&len);
	file_unref(fo);
	return !r&&len==strlen(content)&&!memcmp(buff,content,len);
}

static int mixed_codecs(void){
	struct image image={.data=malloc(IMAGE_CAPACITY)};
	file*root=new_root();
	size_t entries=0;
	int r;
	if(!image.data||!root){
		free(image.data);
		if(root)file_unref(root);
		return ENOMEM;
	}
	add(&image,initramfs_one,INITRAMFS_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_gzip_two,INITRAMFS_GZIP_TWO_SIZE);
	pad(&image,8);
	add(&image,initramfs_lz4_legacy_one,INITRAMFS_LZ4_LEGACY_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_zstd_one,INITRAMFS_ZSTD_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_xz_two,INITRAMFS_XZ_TWO_SIZE);
	pad(&image,4);
	add(&image,initramfs_lzma_two,INITRAMFS_LZMA_TWO_SIZE);
	pad(&image,4);
	add(&image,initramfs_bzip2_one,INITRAMFS_BZIP2_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_lz4_frame_two,INITRAMFS_LZ4_FRAME_TWO_SIZE);
	r=initramfs_extract(root,image.data,image.len,&entries);
	if(!r&&(entries!=12||!expect_file(root,"a","second\n")||
		!expect_file(root,"b","bee\n")))r=EIO;
	file_unref(root);
	free(image.data);
	return r;
}

static int plain_concatenation(void){
	struct image image={.data=malloc(IMAGE_CAPACITY)};
	file*root=new_root();
	size_t entries=0;
	int r;
	if(!image.data||!root){
		free(image.data);
		if(root)file_unref(root);
		return ENOMEM;
	}
	add(&image,initramfs_one,INITRAMFS_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_two,INITRAMFS_TWO_SIZE);
	r=initramfs_extract(root,image.data,image.len,&entries);
	if(!r&&(entries!=3||!expect_file(root,"a","second\n")||
		!expect_file(root,"b","bee\n")))r=EIO;
	file_unref(root);
	free(image.data);
	return r;
}

static int legacy_followed_by_gzip(void){
	struct image image={.data=malloc(IMAGE_CAPACITY)};
	file*root=new_root();
	size_t entries=0;
	int r;
	if(!image.data||!root){
		free(image.data);
		if(root)file_unref(root);
		return ENOMEM;
	}
	add(&image,initramfs_lz4_legacy_one,INITRAMFS_LZ4_LEGACY_ONE_SIZE);
	add(&image,initramfs_gzip_two,INITRAMFS_GZIP_TWO_SIZE);
	r=initramfs_extract(root,image.data,image.len,&entries);
	if(!r&&(entries!=3||!expect_file(root,"a","second\n")||
		!expect_file(root,"b","bee\n")))r=EIO;
	file_unref(root);
	free(image.data);
	return r;
}

static int verified_boot_tail(void){
	struct image image={.data=malloc(IMAGE_CAPACITY)};
	file*root=new_root();
	size_t entries=0;
	int r;
	if(!image.data||!root){
		free(image.data);
		if(root)file_unref(root);
		return ENOMEM;
	}
	add(&image,initramfs_lz4_legacy_one,INITRAMFS_LZ4_LEGACY_ONE_SIZE);
	add(&image,(const uint8_t*)"AVB0",4);
	pad(&image,32);
	r=initramfs_extract(root,image.data,image.len,&entries);
	if(!r&&(entries!=1||!expect_file(root,"a","first\n")))r=EIO;
	file_unref(root);
	if(!r){
		file*fallback=new_root();
		if(!fallback)r=ENOMEM;
		else{
			memset(image.data,0,image.len);
			memcpy(image.data,"AVB0",4);
			r=initramfs_extract(fallback,image.data,image.len,NULL)==EBADMSG?0:EIO;
			file_unref(fallback);
		}
	}
	free(image.data);
	return r;
}

static int damaged_segments(void){
	uint8_t*image=malloc(IMAGE_CAPACITY);
	file*root=new_root();
	int r,result=0;
	if(!image||!root){
		free(image);
		if(root)file_unref(root);
		return ENOMEM;
	}
	memcpy(image,initramfs_gzip_two,INITRAMFS_GZIP_TWO_SIZE);
	image[INITRAMFS_GZIP_TWO_SIZE/2]^=0x40;
	r=initramfs_extract(root,image,INITRAMFS_GZIP_TWO_SIZE,NULL);
	if(r!=EBADMSG)result=EIO;
	else{
		memset(image,0xde,64);
		r=initramfs_extract(root,image,64,NULL);
		if(r!=EBADMSG)result=EIO;
	}
	file_unref(root);
	free(image);
	return result;
}

static int truncated_segment(void){
	file*root=new_root();
	int r;
	if(!root)return ENOMEM;
	r=initramfs_extract(root,initramfs_gzip_two,INITRAMFS_GZIP_TWO_SIZE-3,NULL);
	file_unref(root);
	return r==EBADMSG?0:EIO;
}

static int initramfs_selftest(void){
	int r;
	if((r=mixed_codecs()))return r;
	if((r=plain_concatenation()))return r;
	if((r=legacy_followed_by_gzip()))return r;
	if((r=verified_boot_tail()))return r;
	if((r=damaged_segments()))return r;
	if((r=truncated_segment()))return r;
	log_info("initramfs self test: mixed segments and damage handling passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(initramfs,"initramfs",
	"concatenated newc, gzip, xz, lzma, bzip2, lz4 and zstd segments",
	initramfs_selftest,SELFTEST_DEFAULT);
