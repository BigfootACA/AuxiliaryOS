/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ASCII cpio (newc) archive support
 *
 * This is the same format Linux uses for its initramfs, produced by
 * `cpio --format=newc` or by gen_init_cpio. Every entry is a 110 byte header
 * of ASCII hex fields, followed by the NUL terminated name and then the file
 * data, each padded to a 4 byte boundary. The archive ends with an entry
 * named TRAILER!!!.
 *
 * Nothing here is copied out of the archive except file contents: the image
 * is normally the memory the bootloader placed the initrd in, which stays
 * mapped for the life of the kernel.
 *
 */

#define TAG "cpio"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<readable.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/cpio.h>

#define CPIO_MAGIC_NEWC "070701"
#define CPIO_MAGIC_CRC  "070702"
#define CPIO_TRAILER    "TRAILER!!!"

// every field is 8 ASCII hex digits, the header is exactly 110 bytes
typedef struct cpio_newc_header{
	char magic[6];
	char ino[8];
	char mode[8];
	char uid[8];
	char gid[8];
	char nlink[8];
	char mtime[8];
	char filesize[8];
	char devmajor[8];
	char devminor[8];
	char rdevmajor[8];
	char rdevminor[8];
	char namesize[8];
	char check[8];
}cdecl_attr_packed cpio_newc_header;

static_assert(sizeof(cpio_newc_header)==110,"cpio newc header size mismatch");

// parse one 8 digit ASCII hex field, false when it is not valid hex
static bool parse_hex8(const char*p,uint32_t*out){
	uint32_t v=0;
	for(int i=0;i<8;i++){
		char c=p[i];
		v<<=4;
		if(c>='0'&&c<='9')v|=(uint32_t)(c-'0');
		else if(c>='a'&&c<='f')v|=(uint32_t)(c-'a'+10);
		else if(c>='A'&&c<='F')v|=(uint32_t)(c-'A'+10);
		else return false;
	}
	*out=v;
	return true;
}

// name and data are each padded out to a 4 byte boundary
static size_t pad4(size_t v){
	return round_up(v,4);
}

/*
 * Create every directory along a path, ignoring components that already
 * exist. cpio archives usually list parents before children, but nothing in
 * the format guarantees it.
 */
static int make_parents(file*root,const char*path){
	int r;
	file*cur,*next;
	const char*p=path,*sep;
	char name[FILE_NAME_MAX];
	size_t n;
	cur=file_ref(root);
	for(;;){
		while(*p=='/')p++;
		if(!(sep=strchr(p,'/')))break;
		n=sep-p;
		if(unlikely(n>=sizeof(name))){
			file_unref(cur);
			RET(ENAMETOOLONG);
		}
		memcpy(name,p,n),name[n]=0;
		p=sep;
		if(!n||!strcmp(name,".")||!strcmp(name,".."))continue;
		r=file_open(cur,&next,name,FILE_READ);
		if(r!=0){
			r=file_create(
				cur,&next,name,FILE_DIR|FILE_READ,
				S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH
			);
			if(unlikely(r!=0)){
				file_unref(cur);
				RET(r);
			}
		}
		file_unref(cur);
		cur=next;
	}
	file_unref(cur);
	return 0;
}

// the final component of a path
static const char*basename_of(const char*path){
	const char*s=strrchr(path,'/');
	return s?s+1:path;
}

/*
 * Give what was made the owner the archive says, keeping the set-id bits a
 * change of owner would clear. A filesystem with no owners keeps root.
 */
static void own(file*fo,uid_t uid,gid_t gid,mode_t mode){
	if(!fo||(!uid&&!gid))return;
	if(file_chown(fo,uid,gid))return;
	if(fo->type!=FILE_SYMLINK&&(mode&(S_ISUID|S_ISGID)))(void)file_chmod(fo,mode&07777);
}

static int extract_one(
	file*root,const char*name,mode_t mode,dev_t rdev,
	uid_t uid,gid_t gid,const void*data,size_t len
){
	int r;
	file*dir=NULL,*fo=NULL;
	size_t wrote=0;
	char*target=NULL;
	char parent[FILE_PATH_MAX];
	const char*base=basename_of(name);
	size_t plen=base-name;
	if(unlikely(plen>=sizeof(parent)))RET(ENAMETOOLONG);
	if(unlikely((r=make_parents(root,name))!=0))RET(r);
	// resolve the directory the entry goes in
	if(plen==0)dir=file_ref(root);
	else{
		memcpy(parent,name,plen),parent[plen]=0;
		if(unlikely((r=file_open(root,&dir,parent,FILE_READ))!=0))RET(r);
	}
	if(!base[0]||!strcmp(base,".")){
		// the archive named a directory itself, nothing more to do
		file_unref(dir);
		return 0;
	}
	if(S_ISDIR(mode)){
		r=file_open(dir,&fo,base,FILE_READ);
		if(r!=0)r=file_create(dir,&fo,base,FILE_DIR|FILE_READ,mode&07777);
		own(r?NULL:fo,uid,gid,mode);
		if(likely(r==0))file_unref(fo);
		file_unref(dir);
		return r==0?0:r;
	}
	if(S_ISLNK(mode)){
		if(unlikely(!(target=malloc(len+1)))){
			file_unref(dir);
			RET(ENOMEM);
		}
		memcpy(target,data,len),target[len]=0;
		r=file_symlink(dir,&fo,base,target);
		free(target);
		file_unref(dir);
		if(r)return r;
		own(fo,uid,gid,mode);
		file_unref(fo);
		return 0;
	}
	if(S_ISCHR(mode)||S_ISBLK(mode)){
		r=file_mknod(
			dir,&fo,base,
			S_ISCHR(mode)?FILE_CHAR:FILE_BLOCK,
			mode&07777,rdev
		);
		file_unref(dir);
		if(r)return r;
		own(fo,uid,gid,mode);
		file_unref(fo);
		return 0;
	}
	if(unlikely(!S_ISREG(mode))){
		file_unref(dir);
		RET(ENOTSUP);
	}
	r=file_create(dir,&fo,base,FILE_RW,mode&07777);
	if(unlikely(r!=0)){
		file_unref(dir);
		RET(r);
	}
	if(len>0&&unlikely((r=file_write(fo,data,len,&wrote))!=0)){
		file_unref(fo);
		file_unref(dir);
		RET(r);
	}
	if(unlikely(wrote!=len)){
		file_unref(fo);
		file_unref(dir);
		RET(EIO);
	}
	own(fo,uid,gid,mode);
	file_unref(fo);
	file_unref(dir);
	return 0;
}

int cpio_extract(file*root,const void*image,size_t size,size_t*count){
	int r;
	uint32_t mode,uid,gid,filesize,namesize,rdevmajor,rdevminor;
	size_t off=0,files=0;
	const cpio_newc_header*h;
	const char*name;
	const void*data;
	if(unlikely(!root||!image||size==0))RET(EINVAL);
	if(count)*count=0;
	for(;;){
		if(off+sizeof(cpio_newc_header)>size){
			log_error("archive truncated at offset %"FMT_S,off);
			RET(EINVAL);
		}
		h=image+off;
		if(
			memcmp(h->magic,CPIO_MAGIC_NEWC,6)!=0&&
			memcmp(h->magic,CPIO_MAGIC_CRC,6)!=0
		){
			log_error(
				"bad magic %.6s at offset %"FMT_S", not a newc archive",
				h->magic,off
			);
			RET(EINVAL);
		}
		if(
			!parse_hex8(h->mode,&mode)||
			!parse_hex8(h->uid,&uid)||
			!parse_hex8(h->gid,&gid)||
			!parse_hex8(h->filesize,&filesize)||
			!parse_hex8(h->rdevmajor,&rdevmajor)||
			!parse_hex8(h->rdevminor,&rdevminor)||
			!parse_hex8(h->namesize,&namesize)
		){
			log_error("malformed header at offset %"FMT_S,off);
			RET(EINVAL);
		}
		if(unlikely(namesize==0||namesize>FILE_PATH_MAX)){
			log_error("bad name length %u at offset %"FMT_S,namesize,off);
			RET(EINVAL);
		}
		name=(const char*)h+sizeof(cpio_newc_header);
		if(off+sizeof(cpio_newc_header)+namesize>size){
			log_error("name runs past the end of the archive");
			RET(EINVAL);
		}
		// the name is stored NUL terminated, namesize counts the NUL
		if(unlikely(name[namesize-1]!=0)){
			log_error("unterminated name at offset %"FMT_S,off);
			RET(EINVAL);
		}
		// the data starts after the header and name, padded to 4 bytes
		data=(const void*)h+pad4(sizeof(cpio_newc_header)+namesize);
		if(!strcmp(name,CPIO_TRAILER))break;
		if((const void*)data+filesize>image+size){
			log_error("data of %s runs past the end of the archive",name);
			RET(EINVAL);
		}
		// a leading ./ is conventional in these archives, strip it
		if(name[0]=='.'&&name[1]=='/')name+=2;
		if(name[0]){
			r=extract_one(
				root,name,(mode_t)mode,makedev(rdevmajor,rdevminor),
				(uid_t)uid,(gid_t)gid,data,filesize
			);
			if(unlikely(r!=0))log_warn(
				"extract %s failed: %s",name,strerror(r)
			);
			else files++;
		}
		off=(size_t)((const void*)data-image)+pad4(filesize);
	}
	if(count)*count=files;
	log_verb("extracted %"FMT_S" entries",files);
	return 0;
}

bool cpio_is_valid(const void*image,size_t size){
	const cpio_newc_header*h=image;
	if(unlikely(!image||size<sizeof(cpio_newc_header)))return false;
	return
		memcmp(h->magic,CPIO_MAGIC_NEWC,6)==0||
		memcmp(h->magic,CPIO_MAGIC_CRC,6)==0;
}
