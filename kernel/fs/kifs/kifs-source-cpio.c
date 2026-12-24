/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Read the userspace tree from the plain newc archive already supplied as the
 * boot ramdisk. The archive is immutable, so scan it twice at mount time and
 * keep one contiguous path index for the lifetime of the mount.
 */

#define TAG "kifs"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include"../cpio/cpio-private.h"
#include"kifs-source.h"

#define NEWC_MAGIC "070701"
#define NEWC_MAGIC_SIZE 6U

struct kifs_cpio{
	kifs_node*nodes;
	char*names;
	char*targets;
	size_t count;
	size_t bytes;
	char root[FILE_PATH_MAX];
};

typedef struct newc_scan{
	size_t entries;
	size_t names;
	size_t targets;
	size_t bytes;
}newc_scan;

static bool align_size(size_t value,size_t align,size_t*out){
	size_t padding=(align-(value%align))%align;
	if(value>SIZE_MAX-padding)return false;
	*out=value+padding;
	return true;
}

static int normalize_root(const char*input,char*out,size_t size){
	size_t len;
	if(!input||input[0]!='/'||!size)RET(EINVAL);
	len=strlen(input);
	while(len>1&&input[len-1]=='/')len--;
	if(len>=size)RET(ENAMETOOLONG);
	memcpy(out,input,len),out[len]=0;
	for(size_t i=1;i<len;){
		size_t begin=i;
		while(i<len&&out[i]!='/')i++;
		if(begin==i)RET(EINVAL);
		if((i-begin==1&&out[begin]=='.')||
			(i-begin==2&&out[begin]=='.'&&out[begin+1]=='.'))RET(EINVAL);
		i++;
	}
	return 0;
}

static int normalize_name(const char*raw,size_t len,const char**name,
	size_t*name_len
){
	while(len>=2&&raw[0]=='.'&&raw[1]=='/'){
		raw+=2;
		len-=2;
	}
	while(len&&raw[0]=='/'){
		raw++;
		len--;
	}
	if(len==1&&raw[0]=='.')len=0;
	while(len&&raw[len-1]=='/')len--;
	for(size_t i=0;i<len;){
		size_t begin=i;
		while(i<len&&raw[i]!='/')i++;
		if(begin==i)return EBADMSG;
		if((i-begin==1&&raw[begin]=='.')||
			(i-begin==2&&raw[begin]=='.'&&raw[begin+1]=='.'))
			return EBADMSG;
		i++;
	}
	*name=raw;
	*name_len=len;
	return 0;
}

static int logical_name(const kifs_cpio*cpio,const char*name,size_t len,
	const char**logical,size_t*logical_len
){
	size_t root_len=strlen(cpio->root+1);
	if(!root_len){
		*logical=len?name:NULL;
		*logical_len=len?len:1;
		return 0;
	}
	if(len==root_len&&!memcmp(name,cpio->root+1,root_len)){
		*logical=NULL;
		*logical_len=1;
		return 0;
	}
	if(len>root_len&&!memcmp(name,cpio->root+1,root_len)&&
		name[root_len]=='/'){
		*logical=name+root_len+1;
		*logical_len=len-root_len-1;
		return 0;
	}
	return ENOENT;
}

static file_type node_type(uint32_t mode,bool*valid){
	*valid=true;
	if(S_ISREG(mode))return FILE_NORMAL;
	if(S_ISDIR(mode))return FILE_FOLDER;
	if(S_ISLNK(mode))return FILE_SYMLINK;
	*valid=false;
	return FILE_NORMAL;
}

static int scan_archive(const void*image,size_t size,kifs_cpio*cpio,
	newc_scan*scan,bool fill
){
	const cpio_format*format=&cpio_ascii_format;
	const uint8_t*data=image;
	char *name_out=cpio?cpio->names:NULL;
	char *target_out=cpio?cpio->targets:NULL;
	size_t off=0;
	if(!image||size<format->header_size||
		memcmp(data,NEWC_MAGIC,NEWC_MAGIC_SIZE))RET(EBADMSG);
	for(;;){
		const void*raw;
		const char*name,*logical;
		cpio_header header;
		file_type type;
		size_t name_size,data_off,next,logical_len,path_len;
		bool valid;
		int r;
		if(off>size||size-off<format->header_size)RET(EBADMSG);
		raw=data+off;
		if(memcmp(raw,NEWC_MAGIC,NEWC_MAGIC_SIZE))RET(EBADMSG);
		if(!format->decode(raw,&header))RET(EBADMSG);
		if(!header.namesize||header.namesize>size-off-format->header_size)
			RET(EBADMSG);
		name=raw+format->header_size;
		name_size=header.namesize-1;
		if(name[name_size]||memchr(name,0,name_size))RET(EBADMSG);
		data_off=off+format->header_size+header.namesize;
		if(!align_size(data_off,format->align,&data_off)||
			data_off>size||header.filesize>size-data_off)RET(EBADMSG);
		if(format->trailer(name)){
			for(off=data_off;off<size&&!data[off];)off++;
			if(off==size)return 0;
			/*
			 * Firmware may report an initrd extent that also holds the
			 * verified-boot footer; a valid ramdisk ends before AVB0.
			 */
			if(size-off>=4U&&!memcmp(data+off,"AVB0",4U))return 0;
			/*
			 * An initrd may be several archives in a row: a loader
			 * appends its own files that way. Nothing else may follow.
			 */
			if(off%format->align)RET(EBADMSG);
			continue;
		}
		if((r=normalize_name(name,name_size,&name,&name_size)))RET(r);
		r=logical_name(cpio,name,name_size,&logical,&logical_len);
		if(r==ENOENT)goto next;
		if(r)RET(r);
		type=node_type(header.mode,&valid);
		if(!valid)RET(ENOTSUP);
		if(type==FILE_SYMLINK){
			if(header.filesize>FILE_PATH_MAX||
				memchr(data+data_off,0,header.filesize))RET(EBADMSG);
		}
		if(fill){
			kifs_node*node=&cpio->nodes[scan->entries];
			node->path=name_out;
			node->type=type;
			node->size=type==FILE_FOLDER?0:header.filesize;
			node->mode=header.mode&07777;
			node->uid=header.uid;
			node->gid=header.gid;
			if(!logical){
				*name_out++='/';
			}else{
				*name_out++='/';
				memcpy(name_out,logical,logical_len);
				name_out+=logical_len;
			}
			*name_out++=0;
			if(type==FILE_SYMLINK){
				node->data=target_out;
				memcpy(target_out,data+data_off,header.filesize);
				target_out[header.filesize]=0;
				target_out+=header.filesize+1;
			}else if(type==FILE_NORMAL)node->data=data+data_off;
			else node->data=NULL;
			path_len=logical?logical_len+2:2;
		}
		scan->entries++;
		if(fill)scan->names+=path_len;
		else scan->names+=logical?logical_len+2:2;
		scan->bytes+=type==FILE_FOLDER?0:header.filesize;
		if(type==FILE_SYMLINK)scan->targets+=header.filesize+1;
next:
		if(!align_size(data_off+header.filesize,format->align,&next)||
			next>size)RET(EBADMSG);
		off=next;
	}
}

static void compact_duplicates(kifs_cpio*cpio){
	size_t out=0;
	cpio->bytes=0;
	/*
	 * The later entry counts, in the place of the old one: a directory stays
	 * before its children. Only a directory replaces a directory.
	 */
	for(size_t i=1;i<cpio->count;i++)for(size_t j=0;j<i;j++){
		kifs_node*old=&cpio->nodes[j],*node=&cpio->nodes[i];
		if(!old->path||strcmp(old->path,node->path))continue;
		if(old->type==FILE_FOLDER&&node->type!=FILE_FOLDER)
			log_warn("replace %s failed: %s",node->path,strerror(EISDIR));
		else *old=*node;
		node->path=NULL;
		break;
	}
	for(size_t i=0;i<cpio->count;i++){
		if(!cpio->nodes[i].path)continue;
		if(out!=i)cpio->nodes[out]=cpio->nodes[i];
		cpio->bytes+=cpio->nodes[out].size;
		out++;
	}
	cpio->count=out;
	for(size_t i=1;i<cpio->count;i++){
		kifs_node root;
		if(strcmp(cpio->nodes[i].path,"/"))continue;
		root=cpio->nodes[i];
		memmove(cpio->nodes+1,cpio->nodes,i*sizeof(root));
		cpio->nodes[0]=root;
		break;
	}
}

/* The tree is made in this order, so every parent has to come first. */
static int check_parents(const kifs_cpio*cpio){
	for(size_t i=0;i<cpio->count;i++){
		const char*path=cpio->nodes[i].path;
		size_t len=(size_t)(strrchr(path,'/')-path)?:1U,j=0;
		if(!path[1])continue;
		for(;j<i;j++){
			const kifs_node*node=&cpio->nodes[j];
			if(node->type==FILE_FOLDER&&!strncmp(node->path,path,len)&&!node->path[len])break;
		}
		if(j<i)continue;
		log_error("no directory comes before %s",path);
		RET(EBADMSG);
	}
	return 0;
}

int kifs_cpio_create(const void*image,size_t size,const char*root,
	kifs_cpio**out
){
	kifs_cpio*cpio=NULL;
	newc_scan scan={0},fill={0};
	int r;
	if(!out)RET(EINVAL);
	*out=NULL;
	if(!image||!size||!root)RET(EINVAL);
	if(!(cpio=calloc(1,sizeof(*cpio))))RET(ENOMEM);
	if((r=normalize_root(root,cpio->root,sizeof(cpio->root))))goto fail;
	if((r=scan_archive(image,size,cpio,&scan,false)))goto fail;
	if(!scan.entries){r=ENOENT;goto fail;}
	if(scan.entries>SIZE_MAX/sizeof(*cpio->nodes)){r=EOVERFLOW;goto fail;}
	cpio->nodes=calloc(scan.entries,sizeof(*cpio->nodes));
	cpio->names=malloc(scan.names);
	cpio->targets=scan.targets?malloc(scan.targets):NULL;
	if(!cpio->nodes||!cpio->names||(scan.targets&&!cpio->targets)){
		r=ENOMEM;
		goto fail;
	}
	if((r=scan_archive(image,size,cpio,&fill,true)))goto fail;
	if(fill.entries!=scan.entries||fill.names!=scan.names||
		fill.targets!=scan.targets){r=EIO;goto fail;}
	cpio->count=scan.entries;
	compact_duplicates(cpio);
	if(!cpio->count){r=ENOENT;goto fail;}
	if((r=check_parents(cpio)))goto fail;
	*out=cpio;
	return 0;
fail:
	kifs_cpio_destroy(cpio);
	return r;
}

void kifs_cpio_destroy(kifs_cpio*cpio){
	if(!cpio)return;
	free(cpio->nodes);
	free(cpio->names);
	free(cpio->targets);
	free(cpio);
}

const kifs_node*kifs_cpio_lookup(const kifs_cpio*cpio,const char*path){
	if(!cpio||!path)return NULL;
	for(size_t i=cpio->count;i>0;i--)
		if(!strcmp(cpio->nodes[i-1].path,path))return &cpio->nodes[i-1];
	return NULL;
}

const kifs_node*kifs_cpio_at(const kifs_cpio*cpio,size_t index){
	return cpio&&index<cpio->count?&cpio->nodes[index]:NULL;
}

size_t kifs_cpio_count(const kifs_cpio*cpio){
	return cpio?cpio->count:0;
}

size_t kifs_cpio_bytes(const kifs_cpio*cpio){
	return cpio?cpio->bytes:0;
}

#ifdef CONFIG_KIFS_BUILTIN
static char kifs_root[FILE_PATH_MAX]="/";
#else
static char kifs_root[FILE_PATH_MAX]="/userspace";
#endif
REGISTER_CMDLINE(kifs_root){
	.key="kifs.root=",
	.type=cmd_cb_str,
	.target.ptr=kifs_root,
	.val_len=sizeof(kifs_root),
};

static kifs_cpio*active;
static int active_error;
static bool initialized;

static int cpio_source_init(void){
	void*phys=NULL;
	const void*image;
	size_t size=0,payload;
	int r;
	if(active)return 0;
	if(initialized)return active_error;
	initialized=true;
	if(!fdt_address||!fdt_get_initrd(fdt_address,&phys,&size)||!phys||!size){
		log_error("no ramdisk is available for the userspace source");
		return active_error=ENODEV;
	}
	if((r=initramfs_map_payload(phys,size,&image,&payload)))
		return active_error=r;
	if((r=kifs_cpio_create(image,payload,kifs_root,&active))){
		log_error("cannot use ramdisk root %s: %s",kifs_root,strerror(r));
		return active_error=r;
	}
	log_info("indexed %"FMT_S" entries from the ramdisk at %s",
		active->count,kifs_root);
	return 0;
}

static const kifs_node*cpio_lookup(const char*path){
	return kifs_cpio_lookup(active,path);
}

static const kifs_node*cpio_at(size_t index){
	return kifs_cpio_at(active,index);
}

static size_t cpio_count(void){
	return kifs_cpio_count(active);
}

static size_t cpio_bytes(void){
	return kifs_cpio_bytes(active);
}

const kifs_source kifs_source_cpio={
	.name="ramdisk",
	.init=cpio_source_init,.lookup=cpio_lookup,.at=cpio_at,
	.count=cpio_count,.bytes=cpio_bytes,
};
