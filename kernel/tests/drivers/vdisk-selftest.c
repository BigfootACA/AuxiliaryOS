/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vdisk-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdarg.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/tests/selftest.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/vdisk.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/crypt/hash.h>
#include"../../drivers/storage/vdisk/vdisk-private.h"

#define VDISK_TEST_MAX_IMAGES 32U
#define VDISK_TEST_MAX_SNAPSHOTS 16U
#define VDISK_TEST_MAX_REJECTS 256U
#define VDISK_TEST_REPLY_WORDS 1024U
#define VDISK_TEST_PROP_WORDS 512U

typedef struct vdisk_test_snapshot{
	uint32_t id;
	char id_str[64];
	char name[128];
}vdisk_test_snapshot;

typedef struct vdisk_test_image{
	char rel[256];
	char format[VDISK_FORMAT_MAX];
	uint64_t size;
	char sha256[65];
	unsigned depth;
	unsigned partitions;
	size_t snapshot_count;
	vdisk_test_snapshot snapshots[VDISK_TEST_MAX_SNAPSHOTS];
}vdisk_test_image;

typedef struct vdisk_test_reject{
	char rel[256];
	char format[VDISK_FORMAT_MAX];
	unsigned errors;
	bool fuzz;
}vdisk_test_reject;

typedef struct vdisk_test_reply{
	char device[FILE_NAME_MAX];
	char path[256];
	char format[VDISK_FORMAT_MAX];
	uint32_t instance;
	uint64_t generation;
	uint64_t capacity;
	unsigned logical_block_size;
	bool read_only;
	unsigned chain_depth;
	bool partscan;
	uint64_t cache_bytes;
}vdisk_test_reply;

static unsigned passed,failed;
static uint64_t test_reply[VDISK_TEST_REPLY_WORDS];
static uint64_t test_prop[VDISK_TEST_PROP_WORDS];
static vdisk_test_image test_images[VDISK_TEST_MAX_IMAGES];
static size_t test_image_count;
static vdisk_test_reject test_rejects[VDISK_TEST_MAX_REJECTS];
static size_t test_reject_count;
static vdisk_test_reject test_fuzz[VDISK_TEST_MAX_REJECTS];
static size_t test_fuzz_count;
static bool test_runtime_present;
static char test_runtime_rel[256];
static uint64_t test_runtime_offset;
static uint64_t test_runtime_length;
static bool test_range_scaled_present;
static char test_range_scaled_rel[256];
static char test_range_scaled_format[VDISK_FORMAT_MAX];

static void vdisk_check(bool ok,const char*fmt,...){
	if(ok){passed++;return;}
	va_list ap;
	va_start(ap,fmt);
	char message[256];
	vsnprintf(message,sizeof(message),fmt,ap);
	va_end(ap);
	failed++;
	log_error("FAIL: %s",message);
}

static bool vdisk_error_allowed(int error,unsigned mask){
	if(error<0)error=-error;
	if(error==EINVAL&&(mask&(1U<<0)))return true;
	if(error==EUCLEAN&&(mask&(1U<<1)))return true;
	if(error==ENOENT&&(mask&(1U<<2)))return true;
	if(error==EFBIG&&(mask&(1U<<3)))return true;
	return false;
}

static unsigned vdisk_parse_errors(const char*text){
	unsigned mask=0;
	if(strstr(text,"EINVAL"))mask|=1U<<0;
	if(strstr(text,"EUCLEAN"))mask|=1U<<1;
	if(strstr(text,"ENOENT"))mask|=1U<<2;
	if(strstr(text,"EFBIG"))mask|=1U<<3;
	return mask;
}

static bool vdisk_fixture_path(const char*rel,char*out,size_t size){
	int n=snprintf(out,size,"/vdisk-fixtures/%s",rel);
	return n>0&&(size_t)n<size;
}

static int vdisk_open_fixture(const char*rel,file**out,uint64_t*size){
	char path[FILE_PATH_MAX];
	file*fo=NULL;
	uint64_t length=0;
	int r;
	if(!vdisk_fixture_path(rel,path,sizeof(path)))return ENAMETOOLONG;
	if((r=file_open(NULL,&fo,path,FILE_READ)))return r;
	if(size){
		if((r=file_get_size64(fo,&length))){
			file_unref(fo);
			return r;
		}
		*size=length;
	}
	*out=fo;
	return 0;
}

static int vdisk_fixture_read(const char*rel,uint8_t**data,size_t*size){
	file*fo=NULL;
	uint64_t length=0;
	uint8_t*buff;
	int r;
	if(!data||!size)return EINVAL;
	*data=NULL;*size=0;
	if((r=vdisk_open_fixture(rel,&fo,&length)))return r;
	if(length>(64U<<20)){file_unref(fo);return EFBIG;}
	if(!(buff=malloc((size_t)length+1))){
		file_unref(fo);
		return ENOMEM;
	}
	if((r=file_pread(fo,0,buff,(size_t)length))){
		free(buff);
		file_unref(fo);
		return r;
	}
	file_unref(fo);
	buff[length]=0;
	*data=buff;*size=(size_t)length;
	return 0;
}

static int vdisk_sha256(const uint8_t*data,size_t length,char out[65]){
	static const char hex[]="0123456789abcdef";
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE];
	size_t offset=0;
	int r;
	if(!hash)return ENOMEM;
	while(offset<length){
		size_t chunk=MIN(length-offset,(size_t)(64U<<10));
		if((r=crypto_hash_update(hash,data+offset,chunk)))break;
		offset+=chunk;
	}
	if(!r)r=crypto_hash_final(hash,digest,sizeof(digest));
	crypto_hash_free(hash);
	if(r)return r;
	for(size_t i=0;i<sizeof(digest);i++){
		out[i*2]=hex[digest[i]>>4];
		out[i*2+1]=hex[digest[i]&15];
	}
	out[64]=0;
	return 0;
}

static int vdisk_create_file(file*backing,const char*format,bool read_only,
	bool partscan,uint64_t cache_bytes,vdisk_test_reply*out,int*status_out){
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len=0;
	uint64_t request[64];
	int status=0,r;
	if(!backing||!out)return EINVAL;
	memset(out,0,sizeof(*out));
	if(status_out)*status_out=0;
	ipcbus_writer_init(&w,request,sizeof(request));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"backing");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"format");ipcbus_write_string(&w,format);
	ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,read_only);
	ipcbus_write_key(&w,"partscan");ipcbus_write_bool(&w,partscan);
	if(cache_bytes){
		ipcbus_write_key(&w,"cache_bytes");
		ipcbus_write_int(&w,(int64_t)cache_bytes);
	}
	ipcbus_write_map_end(&w);
	r=w.error?w.error:ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_files(NULL,VDISK_OBJECT_PATH,"Create",data,len,
		&backing,1,test_reply,sizeof(test_reply),&reply_len,&status,0);
	ipcbus_writer_fini(&w);
	if(status_out)*status_out=status;
	if(r)return r;
	if(status)return 0;
	ipcbus_view reply=ipcbus_view_root(test_reply,reply_len,NULL);
	const char*device=ipcbus_view_string(ipcbus_view_get(reply,"device"),NULL);
	const char*path=ipcbus_view_string(ipcbus_view_get(reply,"path"),NULL);
	const char*format_name=ipcbus_view_string(ipcbus_view_get(reply,"format"),NULL);
	int64_t number;
	bool boolean;
	if(!device||!path||!format_name)return EINVAL;
	strlcpy(out->device,device,sizeof(out->device));
	strlcpy(out->path,path,sizeof(out->path));
	strlcpy(out->format,format_name,sizeof(out->format));
	if(!ipcbus_view_int(ipcbus_view_get(reply,"instance"),&number)||
	   number<1||number>UINT32_MAX)return EINVAL;
	out->instance=(uint32_t)number;
	if(!ipcbus_view_int(ipcbus_view_get(reply,"generation"),&number)||number<1)
		return EINVAL;
	out->generation=(uint64_t)number;
	if(!ipcbus_view_int(ipcbus_view_get(reply,"capacity"),&number)||number<0)
		return EINVAL;
	out->capacity=(uint64_t)number;
	if(!ipcbus_view_int(ipcbus_view_get(reply,"logical_block_size"),&number)||
	   number<512)return EINVAL;
	out->logical_block_size=(unsigned)number;
	if(!ipcbus_view_bool(ipcbus_view_get(reply,"read_only"),&boolean))
		return EINVAL;
	out->read_only=boolean;
	if(!ipcbus_view_int(ipcbus_view_get(reply,"chain_depth"),&number)||number<0)
		return EINVAL;
	out->chain_depth=(unsigned)number;
	if(!ipcbus_view_bool(ipcbus_view_get(reply,"partscan"),&boolean))
		return EINVAL;
	out->partscan=boolean;
	if(!ipcbus_view_int(ipcbus_view_get(reply,"cache_bytes"),&number)||number<0)
		return EINVAL;
	out->cache_bytes=(uint64_t)number;
	return 0;
}

static int vdisk_create_call(const char*rel,const char*format,bool read_only,
	bool partscan,uint64_t cache_bytes,vdisk_test_reply*out,int*status_out){
	file*backing=NULL;
	int r;
	if((r=vdisk_open_fixture(rel,&backing,NULL)))return r;
	r=vdisk_create_file(backing,format,read_only,partscan,cache_bytes,out,
		status_out);
	file_unref(backing);
	return r;
}

static int vdisk_root_call(const char*method,uint32_t instance,
	uint64_t generation,bool include_generation,size_t*reply_len){
	ipcbus_writer w;
	const void*data;
	size_t len;
	uint64_t request[16];
	int status=0,r;
	ipcbus_writer_init(&w,request,sizeof(request));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	if(include_generation){
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,(int64_t)generation);
	}
	ipcbus_write_map_end(&w);
	r=w.error?w.error:ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call(NULL,VDISK_OBJECT_PATH,method,data,len,
		test_reply,sizeof(test_reply),reply_len,&status,0);
	ipcbus_writer_fini(&w);
	if(r)return r;
	return status;
}

static int vdisk_leaf_call(const char*path,const char*method,
	uint32_t instance,uint64_t generation,bool include_instance,
	bool include_generation,size_t*reply_len){
	ipcbus_writer w;
	const void*data;
	size_t len;
	uint64_t request[32];
	int status=0,r;
	if(include_instance||include_generation){
		ipcbus_writer_init(&w,request,sizeof(request));
		ipcbus_write_map_begin(&w);
		if(include_instance){
			ipcbus_write_key(&w,"instance");
			ipcbus_write_int(&w,(int64_t)instance);
		}
		if(include_generation){
			ipcbus_write_key(&w,"generation");
			ipcbus_write_int(&w,(int64_t)generation);
		}
		ipcbus_write_map_end(&w);
		r=w.error?w.error:ipcbus_writer_finish(&w,&data,&len);
		ipcbus_writer_fini(&w);
		if(r)return r;
	}else{
		data=NULL;len=0;
	}
	r=ipcbus_kconn_call(NULL,path,method,data,len,
		test_reply,sizeof(test_reply),reply_len,&status,0);
	if(r)return r;
	return status;
}

static int vdisk_property(const char*path,const char*name,size_t*len){
	return ipcbus_kproperty_get(path,name,test_prop,sizeof(test_prop),len,NULL);
}

static int vdisk_root_count(uint64_t*count){
	size_t len=0;
	int r;
	*count=0;
	if((r=vdisk_property(VDISK_OBJECT_PATH,"Count",&len)))return r;
	ipcbus_view view=ipcbus_view_root(test_prop,len,NULL);
	int64_t value;
	if(!ipcbus_view_int(view,&value)||value<0)return EINVAL;
	*count=(uint64_t)value;
	return 0;
}

static int vdisk_check_capabilities(const char*path){
	size_t len=0;
	int r;
	if((r=vdisk_property(path,"Capabilities",&len)))return r;
	ipcbus_view view=ipcbus_view_root(test_prop,len,NULL);
	ipcbus_view methods=ipcbus_view_get(view,"methods");
	if(ipcbus_view_type(methods)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	return 0;
}

static int vdisk_check_chain_property(const char*path,unsigned depth,
	const char*last_format){
	size_t len=0;
	int r;
	if((r=vdisk_property(path,"Chain",&len)))return r;
	ipcbus_view view=ipcbus_view_root(test_prop,len,NULL);
	if(ipcbus_view_type(view)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	if(ipcbus_view_count(view)!=depth+1U)return EUCLEAN;
	ipcbus_view last=ipcbus_view_at(view,ipcbus_view_count(view)-1);
	int64_t index;
	const char*format;
	if(!ipcbus_view_int(ipcbus_view_get(last,"depth"),&index)||
	   index!=(int64_t)depth)return EUCLEAN;
	if(!(format=ipcbus_view_string(ipcbus_view_get(last,"format"),NULL))||
	   strcmp(format,last_format))return EUCLEAN;
	return 0;
}

static int vdisk_check_backing_property(const char*path,unsigned depth){
	size_t len=0;
	int r;
	if((r=vdisk_property(path,"Backing",&len)))return r;
	ipcbus_view view=ipcbus_view_root(test_prop,len,NULL);
	bool present;
	int64_t got_depth;
	if(!ipcbus_view_bool(ipcbus_view_get(view,"present"),&present))
		return EINVAL;
	if(present!=(depth>0))return EUCLEAN;
	if(!ipcbus_view_int(ipcbus_view_get(view,"depth"),&got_depth)||
	   got_depth!=(int64_t)depth)return EUCLEAN;
	return 0;
}

static int vdisk_check_snapshots_view(ipcbus_view snapshots,
	const vdisk_test_image*image){
	if(ipcbus_view_type(snapshots)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	if(ipcbus_view_count(snapshots)!=image->snapshot_count)return EUCLEAN;
	for(size_t i=0;i<image->snapshot_count;i++){
		ipcbus_view row=ipcbus_view_at(snapshots,i);
		const char*id_str=ipcbus_view_string(ipcbus_view_get(row,"id_str"),NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t id=0;
		if(!ipcbus_view_int(ipcbus_view_get(row,"id"),&id)||
		   (uint32_t)id!=image->snapshots[i].id)return EUCLEAN;
		if(!id_str||strcmp(id_str,image->snapshots[i].id_str))return EUCLEAN;
		if(!name||strcmp(name,image->snapshots[i].name))return EUCLEAN;
	}
	return 0;
}

static void vdisk_test_good(const vdisk_test_image*image,const char*format,
	bool lifecycle,uint64_t cache_bytes){
	vdisk_test_reply reply;
	gendisk*disk=NULL;
	uint8_t*raw=NULL;
	uint8_t*writebuf=NULL;
	char digest[65];
	char path[FILE_PATH_MAX];
	int status=0,r;
	r=vdisk_create_call(image->rel,format?format:image->format,true,
		image->partitions>0,cache_bytes,&reply,&status);
	if(r||status){
		vdisk_check(false,"P0/P1 create %s (%s): %d",image->rel,
			format?format:image->format,r?r:status);
		return;
	}
	vdisk_check(!strcmp(reply.format,"qcow2"),"P0 format %s",image->rel);
	vdisk_check(reply.capacity==image->size,"P1 capacity %s",image->rel);
	vdisk_check(reply.logical_block_size==512,"P1 logical block %s",
		image->rel);
	vdisk_check(reply.read_only,"P2 read-only %s",image->rel);
	vdisk_check(reply.chain_depth==image->depth,"P1 chain depth %s",
		image->rel);
	vdisk_check(reply.partscan==(image->partitions>0),"P1 partscan %s",
		image->rel);
	if(cache_bytes){
		vdisk_check(reply.cache_bytes>0&&reply.cache_bytes<=cache_bytes,
			"P2 cache cap %s",image->rel);
	}
	vdisk_check(reply.cache_bytes>0&&reply.cache_bytes<=VDISK_MAX_CACHE_BYTES,
		"P2 cache limit %s",image->rel);
	vdisk_check(!strncmp(reply.path,VDISK_OBJECT_PATH "/",
		strlen(VDISK_OBJECT_PATH)+1)&&
		!strcmp(reply.path+strlen(VDISK_OBJECT_PATH)+1,reply.device),
		"P1 object path %s",image->rel);
	disk=blk_disk_get_by_name(reply.device);
	vdisk_check(disk!=NULL,"P1 block publish %s",image->rel);
	if(!disk)goto detach;
	vdisk_check(disk->capacity==image->size/BLOCK_SECTOR_SIZE,
		"P1 capacity sectors %s",image->rel);
	if(image->partitions){
		char part[FILE_NAME_MAX];
		snprintf(part,sizeof(part),"%s1",reply.device);
		gendisk*child=blk_disk_get_by_name(part);
		vdisk_check(child!=NULL&&child->capacity==2048U,
			"P1 partition scan %s",image->rel);
		if(child)blk_disk_put(child);
	}
	if(!(raw=malloc((size_t)image->size))){
		vdisk_check(false,"P1 allocate read buffer %s",image->rel);
		goto detach;
	}
	r=blk_read(disk,0,raw,(size_t)image->size);
	vdisk_check(r==0,"P1 raw read %s",image->rel);
	if(!r){
		r=vdisk_sha256(raw,(size_t)image->size,digest);
		vdisk_check(r==0&&!strcmp(digest,image->sha256),
			"P2 sha256 readback %s",image->rel);
	}
	snprintf(path,sizeof(path),"/dev/%s",reply.device);
	file*dev=NULL;
	if(!file_open(NULL,&dev,path,FILE_READ)){
		uint8_t partial[512];
		uint64_t offset=(image->size>1024)?image->size/2-123:0;
		size_t length=(size_t)MIN((uint64_t)sizeof(partial),
			image->size-offset);
		r=file_pread(dev,(off_t)offset,partial,length);
		vdisk_check(r==0&&!memcmp(partial,raw+offset,length),
			"P1 partial raw I/O %s",image->rel);
		file_unref(dev);
	}else vdisk_check(false,"P1 open %s",path);
	file*writer=NULL;
	r=file_open(NULL,&writer,path,FILE_WRITE);
	vdisk_check(r==EROFS&&!writer,"P2 read-only dev open %s",image->rel);
	if(writer)file_unref(writer);
	writebuf=calloc(1,BLOCK_SECTOR_SIZE);
	vdisk_check(writebuf&&blk_write(disk,0,writebuf,BLOCK_SECTOR_SIZE)==EROFS,
		"P2 read-only write %s",image->rel);
	vdisk_check(blk_flush(disk)==0,"P2 flush %s",image->rel);
	size_t reply_len=0;
	r=vdisk_root_call("Flush",reply.instance,reply.generation,true,&reply_len);
	vdisk_check(r==0,"P1 ipcbus flush %s",image->rel);
	r=vdisk_leaf_call(reply.path,"Flush",reply.instance,reply.generation,
		true,true,&reply_len);
	vdisk_check(r==0,"P1 leaf flush %s",image->rel);
	r=vdisk_root_call("Inspect",reply.instance,reply.generation,true,&reply_len);
	vdisk_check(r==0,"P1 root inspect %s",image->rel);
	if(!r){
		ipcbus_view map=ipcbus_view_root(test_reply,reply_len,NULL);
		const char*format_name=ipcbus_view_string(
			ipcbus_view_get(map,"format"),NULL);
		int64_t capacity=0,chain_depth=0;
		bool read_only=false;
		vdisk_check(format_name&&!strcmp(format_name,"qcow2"),
			"P1 inspect format %s",image->rel);
		vdisk_check(ipcbus_view_int(ipcbus_view_get(map,"capacity"),
			&capacity)&&capacity==(int64_t)image->size,
			"P1 inspect capacity %s",image->rel);
		vdisk_check(ipcbus_view_bool(ipcbus_view_get(map,"read_only"),
			&read_only)&&read_only,"P2 inspect read-only %s",image->rel);
		vdisk_check(ipcbus_view_int(ipcbus_view_get(map,"chain_depth"),
			&chain_depth)&&chain_depth==(int64_t)image->depth,
			"P1 inspect chain depth %s",image->rel);
		int64_t cache_value=0;
		vdisk_check(ipcbus_view_int(ipcbus_view_get(map,"cache_bytes"),
			&cache_value)&&(uint64_t)cache_value==reply.cache_bytes,
			"P2 inspect cache bytes %s",image->rel);
		ipcbus_view backing=ipcbus_view_get(map,"backing");
		bool present=false;
		int64_t depth=0;
		vdisk_check(ipcbus_view_bool(ipcbus_view_get(backing,"present"),
			&present)&&present==(image->depth>0)&&
			ipcbus_view_int(ipcbus_view_get(backing,"depth"),&depth)&&
			depth==(int64_t)image->depth,"P2 inspect backing %s",image->rel);
		vdisk_check(!vdisk_check_snapshots_view(
			ipcbus_view_get(map,"snapshots"),image),
			"P2 inspect snapshots %s",image->rel);
	}
	r=vdisk_leaf_call(reply.path,"Inspect",reply.instance,reply.generation,
		true,true,&reply_len);
	vdisk_check(r==0&&ipcbus_view_type(ipcbus_view_root(test_reply,
		reply_len,NULL))==IPCBUS_TYPE_MAP,"P1 leaf inspect %s",image->rel);
	size_t prop_len=0;
	if(!vdisk_property(reply.path,"Format",&prop_len)){
		const char*format_name=ipcbus_view_string(
			ipcbus_view_root(test_prop,prop_len,NULL),NULL);
		vdisk_check(format_name&&!strcmp(format_name,"qcow2"),
			"P1 property format %s",image->rel);
	}else vdisk_check(false,"P1 property format missing %s",image->rel);
	if(!vdisk_property(reply.path,"Capacity",&prop_len)){
		int64_t value=0;
		vdisk_check(ipcbus_view_int(ipcbus_view_root(test_prop,
			prop_len,NULL),&value)&&value==(int64_t)image->size,
			"P1 property capacity %s",image->rel);
	}else vdisk_check(false,"P1 property capacity missing %s",image->rel);
	if(!vdisk_property(reply.path,"ReadOnly",&prop_len)){
		bool value=false;
		vdisk_check(ipcbus_view_bool(ipcbus_view_root(test_prop,
			prop_len,NULL),&value)&&value,
			"P2 property read-only %s",image->rel);
	}else vdisk_check(false,"P2 property read-only missing %s",image->rel);
	vdisk_check(!vdisk_check_chain_property(reply.path,image->depth,
		!strcmp(image->rel,"good/raw-child.qcow2")?"raw":"qcow2"),
		"P1 property chain %s",image->rel);
	vdisk_check(!vdisk_check_backing_property(reply.path,image->depth),
		"P2 property backing %s",image->rel);
	vdisk_check(!vdisk_check_capabilities(reply.path),
		"P0 property capabilities %s",image->rel);
	if(!vdisk_property(reply.path,"Snapshots",&prop_len)){
		ipcbus_view value=ipcbus_view_root(test_prop,prop_len,NULL);
		vdisk_check(!vdisk_check_snapshots_view(value,image),
			"P2 property snapshots %s",image->rel);
	}else vdisk_check(false,"P2 property snapshots missing %s",
		image->rel);
	if(!vdisk_property(reply.path,"State",&prop_len)){
		ipcbus_view value=ipcbus_view_root(test_prop,prop_len,NULL);
		bool ready=false;
		vdisk_check(ipcbus_view_bool(ipcbus_view_get(value,"ready"),&ready)&&
			ready,"P1 property state %s",image->rel);
	}else vdisk_check(false,"P1 property state missing %s",image->rel);
	blk_disk_put(disk);
	disk=NULL;
	if(lifecycle){
		size_t len=0;
		r=vdisk_root_call("Inspect",reply.instance,reply.generation+1,true,
			&len);
		vdisk_check(r==-ESTALE,"P1 stale generation %s",image->rel);
		r=vdisk_root_call("Detach",reply.instance,reply.generation+1,true,
			&len);
		vdisk_check(r==-ESTALE,"P1 stale detach generation %s",image->rel);
		file*holder=NULL;
		if(!file_open(NULL,&holder,path,FILE_READ)){
			r=vdisk_root_call("Detach",reply.instance,reply.generation,
				true,&len);
			vdisk_check(r==-EBUSY,"P1 busy detach %s",image->rel);
			file_unref(holder);
		}else vdisk_check(false,"P1 open holder %s",image->rel);
		r=vdisk_leaf_call(reply.path,"Detach",reply.instance,
			reply.generation,true,true,&len);
		vdisk_check(r==0,"P1 leaf detach %s",image->rel);
		r=vdisk_root_call("Detach",reply.instance,reply.generation,true,&len);
		vdisk_check(r==-ENODEV,"P1 stale detach %s",image->rel);
	}else{
		size_t len=0;
		r=vdisk_root_call("Detach",reply.instance,reply.generation,true,&len);
		vdisk_check(r==0,"P1 detach %s",image->rel);
	}
	{
		gendisk*gone=blk_disk_get_by_name(reply.device);
		vdisk_check(gone==NULL,"P1 detach removes device %s",image->rel);
		if(gone)blk_disk_put(gone);
	}
	if(image->partitions){
		char part[FILE_NAME_MAX];
		snprintf(part,sizeof(part),"%s1",reply.device);
		gendisk*child=blk_disk_get_by_name(part);
		vdisk_check(child==NULL,"P1 detach removes partition %s",image->rel);
		if(child)blk_disk_put(child);
	}
	goto out;
detach:
	if(disk)blk_disk_put(disk);
	{
		size_t len=0;
		r=vdisk_root_call("Detach",reply.instance,reply.generation,true,&len);
		vdisk_check(r==0,"P1 cleanup detach %s",image->rel);
	}
out:
	free(raw);
	free(writebuf);
}

static void vdisk_test_reject_case(const vdisk_test_reject*tc,bool fuzz){
	vdisk_test_reply reply;
	uint64_t before=0,after=0;
	uint64_t started;
	int status=0;
	int r;
	vdisk_root_count(&before);
	started=timer_read_milliseconds();
	r=vdisk_create_call(tc->rel,tc->format,true,false,0,&reply,&status);
	if(!strcmp(tc->rel,"bad/zstd-one-byte-frames.qcow2"))
		vdisk_check(timer_read_milliseconds()-started<1000,
			"S2 zstd frame validation under 1000 ms");
	if(!r&&!status){
		size_t len=0;
		(void)vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
		vdisk_check(false,"%s %s accepted",fuzz?"P0 fuzz corpus":
			"P2 fail-closed",tc->rel);
		return;
	}
	if(r){
		vdisk_check(false,"%s %s transport %d",fuzz?"P0 fuzz corpus":
			"P2 fail-closed",tc->rel,r);
		return;
	}
	vdisk_check(vdisk_error_allowed(status,tc->errors),
		"%s %s status %d",fuzz?"P0 fuzz corpus":"P2 fail-closed",
		tc->rel,status);
	vdisk_root_count(&after);
	vdisk_check(before==after,"%s %s left no device",fuzz?"P0 fuzz corpus":
		"P2 fail-closed",tc->rel);
}

static void vdisk_test_block_source(const vdisk_test_image*image){
	uint8_t*data=NULL,*padded=NULL;
	size_t size=0,rounded;
	gendisk*ramdisk=NULL;
	file*block=NULL;
	vdisk_test_reply reply;
	uint8_t*readback=NULL;
	char digest[65];
	const char*format="auto";
	int status=0,r;
	if((r=vdisk_fixture_read(image->rel,&data,&size))){
		vdisk_check(false,"P1 block source fixture read %s",image->rel);
		return;
	}
	rounded=(size+BLOCK_SECTOR_SIZE-1)&~(uint64_t)(BLOCK_SECTOR_SIZE-1);
	if(!(padded=calloc(1,rounded?rounded:BLOCK_SECTOR_SIZE))){
		free(data);
		vdisk_check(false,"P1 block source allocate");
		return;
	}
	memcpy(padded,data,size);
	free(data);
	if((r=ramdisk_create("vdisk-src-blk",makedev(241,9),rounded,&ramdisk))){
		vdisk_check(false,"P1 block source ramdisk %d",r);
		free(padded);
		return;
	}
	if((r=blk_write(ramdisk,0,padded,rounded))){
		vdisk_check(false,"P1 block source seed %d",r);
		goto out;
	}
	if((r=file_open(NULL,&block,"/dev/vdisk-src-blk",FILE_READ))){
		vdisk_check(false,"P1 block source reopen %d",r);
		goto out;
	}
	{
		ipcbus_writer w;
		const void*request_data;
		size_t request_len,reply_len=0;
		uint64_t request[32];
		ipcbus_writer_init(&w,request,sizeof(request));
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"backing");ipcbus_write_fd(&w,0);
		ipcbus_write_key(&w,"format");ipcbus_write_string(&w,format);
		ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,true);
		ipcbus_write_key(&w,"partscan");ipcbus_write_bool(&w,false);
		ipcbus_write_map_end(&w);
		r=w.error?w.error:ipcbus_writer_finish(&w,&request_data,&request_len);
		if(!r)r=ipcbus_kconn_call_files(NULL,VDISK_OBJECT_PATH,"Create",
			request_data,request_len,&block,1,test_reply,sizeof(test_reply),
			&reply_len,&status,0);
		ipcbus_writer_fini(&w);
		file_unref(block);block=NULL;
		if(r||status){
			vdisk_check(false,"P1 block source create %d",r?r:status);
			goto out;
		}
		ipcbus_view map=ipcbus_view_root(test_reply,reply_len,NULL);
		const char*device=ipcbus_view_string(
			ipcbus_view_get(map,"device"),NULL);
		int64_t number=0;
		if(!device||!ipcbus_view_int(ipcbus_view_get(map,"instance"),
		   &number)){vdisk_check(false,"P1 block source reply");goto out;}
		memset(&reply,0,sizeof(reply));
		strlcpy(reply.device,device,sizeof(reply.device));
		reply.instance=(uint32_t)number;
		ipcbus_view_int(ipcbus_view_get(map,"generation"),&number);
		reply.generation=(uint64_t)number;
	}
	if(!(readback=malloc((size_t)image->size))){
		vdisk_check(false,"P1 block source readback alloc");
		goto out_reply;
	}
	{
		gendisk*disk=blk_disk_get_by_name(reply.device);
		if(!disk){vdisk_check(false,"P1 block source publish");goto out_reply;}
		r=blk_read(disk,0,readback,(size_t)image->size);
		blk_disk_put(disk);
		if(r){vdisk_check(false,"P1 block source read %d",r);goto out_reply;}
		r=vdisk_sha256(readback,(size_t)image->size,digest);
		vdisk_check(!r&&!strcmp(digest,image->sha256),
			"P1 block source sha256");
	}
out_reply:
	{
		size_t len=0;
		r=vdisk_root_call("Detach",reply.instance,reply.generation,true,&len);
		vdisk_check(r==0,"P1 block source detach %d",r);
	}
out:
	free(readback);
	if(block)file_unref(block);
	if(ramdisk)del_disk(ramdisk);
	free(padded);
}

typedef struct vdisk_test_detach_ctx{
	gendisk*disk;
	uint8_t buffer[BLOCK_SECTOR_SIZE];
	uint32_t instance;
	uint64_t generation;
	size_t reply_len;
	int io_result;
	int detach_result;
	completion io_done;
}vdisk_test_detach_ctx;

static int vdisk_test_detach_worker(void*data){
	vdisk_test_detach_ctx*ctx=data;
	ctx->detach_result=vdisk_root_call("Detach",ctx->instance,
		ctx->generation,true,&ctx->reply_len);
	return 0;
}

static int vdisk_test_detach_io_worker(void*data){
	vdisk_test_detach_ctx*ctx=data;
	ctx->io_result=blk_read(ctx->disk,0,ctx->buffer,
		sizeof(ctx->buffer));
	complete(&ctx->io_done);
	return 0;
}

static __attribute__((noinline)) void vdisk_test_leaf_args(
	const vdisk_test_image*image){
	vdisk_test_reply reply;
	size_t len=0;
	int status=0,r;
	r=vdisk_create_call(image->rel,image->format,true,false,0,&reply,&status);
	if(r||status){
		vdisk_check(false,"SF1 attach %s: %d",image->rel,r?r:status);
		return;
	}
	r=vdisk_leaf_call(reply.path,"Detach",0,0,false,false,&len);
	vdisk_check(r==-EINVAL,"SF1 leaf detach without args status %d",r);
	r=vdisk_leaf_call(reply.path,"Detach",0,reply.generation,false,true,&len);
	vdisk_check(r==-EINVAL,"SF1 leaf detach missing instance status %d",r);
	r=vdisk_leaf_call(reply.path,"Detach",reply.instance,0,true,false,&len);
	vdisk_check(r==-EINVAL,"SF1 leaf detach missing generation status %d",r);
	r=vdisk_leaf_call(reply.path,"Detach",reply.instance,
		reply.generation+1,true,true,&len);
	vdisk_check(r==-ESTALE,"SF1 leaf detach stale generation status %d",r);
	r=vdisk_leaf_call(reply.path,"Detach",reply.instance+1,reply.generation,
		true,true,&len);
	vdisk_check(r==-ESTALE,"SF1 leaf detach wrong instance status %d",r);
	r=vdisk_leaf_call(reply.path,"Detach",reply.instance,reply.generation,
		true,true,&len);
	vdisk_check(r==0,"SF1 leaf detach valid status %d",r);
	if(r){
		len=0;
		(void)vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
	}
}

static __attribute__((noinline)) void vdisk_test_detach_inflight(
	const vdisk_test_image*image){
	vdisk_test_detach_ctx ctx;
	vdisk_test_reply reply;
	gendisk*host=NULL,*probe=NULL,*gone=NULL;
	task*detach_task=NULL,*io_task=NULL;
	uint64_t deadline;
	bool stopped=false,io_completed=false;
	size_t len=0;
	int status=0,code=0,r;
	memzero(&ctx,sizeof(ctx));
	memset(&reply,0,sizeof(reply));
	r=vdisk_create_call(image->rel,image->format,true,false,0,&reply,&status);
	if(r||status){
		vdisk_check(false,"MF2 attach %s: %d",image->rel,r?r:status);
		return;
	}
	host=blk_disk_get_by_name(reply.device);
	vdisk_check(host!=NULL,"MF2 find device %s",image->rel);
	if(!host)goto cleanup;
	uint64_t id=host->registry_id;
	blk_disk_put(host);
	host=NULL;
	probe=blk_disk_probe_get_by_id(id);
	vdisk_check(probe!=NULL,"MF2 pin probe %s",image->rel);
	if(!probe)goto cleanup;
	ctx.disk=probe;
	ctx.instance=reply.instance;
	ctx.generation=reply.generation;
	completion_init(&ctx.io_done,"vdisk-io-done");
	detach_task=task_create_kernel_ex("vdisk-detach",
		vdisk_test_detach_worker,&ctx,TASK_PRIORITY_DEFAULT,false);
	if(!detach_task||task_start(detach_task)){
		vdisk_check(false,"MF2 start detach worker");
		detach_task=NULL;
		goto cleanup;
	}
	deadline=timer_read_milliseconds()+1000;
	while(timer_read_milliseconds()<deadline){
		spinlock_lock(&probe->lifetime_lock);
		stopped=probe->probe_stopped;
		spinlock_unlock(&probe->lifetime_lock);
		if(stopped)break;
		task_msleep(1);
	}
	vdisk_check(stopped,"MF2 detach reaches probe stop %s",image->rel);
	if(!stopped)goto cleanup;
	io_task=task_create_kernel_ex("vdisk-probe-io",
		vdisk_test_detach_io_worker,&ctx,TASK_PRIORITY_DEFAULT,false);
	if(!io_task||task_start(io_task)){
		vdisk_check(false,"MF2 start probe I/O worker");
		io_task=NULL;
		goto cleanup;
	}
	io_completed=wait_for_completion_timeout(&ctx.io_done,1000)!=ETIMEDOUT;
	vdisk_check(io_completed,"MF2 in-flight probe I/O completes %s",image->rel);
	if(io_completed)
		vdisk_check(ctx.io_result==0,"MF2 probe I/O status %d",ctx.io_result);
	blk_disk_probe_put(probe);
	probe=NULL;
	if(io_task){
		code=0;
		vdisk_check(task_join(io_task,&code)==0&&!code,
			"MF2 join probe I/O worker");
		io_task=NULL;
	}
	if(detach_task){
		code=0;
		vdisk_check(task_join(detach_task,&code)==0&&!code,
			"MF2 join detach worker");
		detach_task=NULL;
	}
	vdisk_check(ctx.detach_result==0,"MF2 detach result %d",ctx.detach_result);
	if(ctx.detach_result){
		len=0;
		(void)vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
	}
	gone=blk_disk_get_by_name(reply.device);
	vdisk_check(gone==NULL,"MF2 detach removes device");
	if(gone){
		blk_disk_put(gone);
		gone=NULL;
	}
	goto out;
cleanup:
	if(probe){blk_disk_probe_put(probe);probe=NULL;}
	if(io_task){
		code=0;
		(void)task_join(io_task,&code);
	}
	if(detach_task){
		code=0;
		(void)task_join(detach_task,&code);
	}
	if(reply.instance){
		len=0;
		(void)vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
	}
out:
	if(gone)blk_disk_put(gone);
}

static __attribute__((noinline)) void vdisk_test_runtime_error(void){
	char path[FILE_PATH_MAX]="/tmp/vdisk-runtime-error.qcow2";
	file*fo=NULL,*backing=NULL;
	uint8_t*data=NULL;
	uint8_t corrupt[512],buffer[BLOCK_SECTOR_SIZE];
	size_t size=0,corrupt_len;
	vdisk_test_reply reply;
	gendisk*disk=NULL;
	int status=0,r;
	memset(&reply,0,sizeof(reply));
	if(!test_runtime_present){
		vdisk_check(false,"MF1 runtime metadata missing");
		return;
	}
	if((r=vdisk_fixture_read(test_runtime_rel,&data,&size))){
		vdisk_check(false,"MF1 read fixture %d",r);
		return;
	}
	if((r=file_open(NULL,&fo,path,FILE_CREATE|FILE_RW))){
		vdisk_check(false,"MF1 create temp %d",r);
		goto out;
	}
	if((r=file_truncate(fo,0))||(r=file_pwrite(fo,0,data,size))){
		vdisk_check(false,"MF1 write temp %d",r);
		goto out;
	}
	file_unref(fo);
	fo=NULL;
	if((r=file_open(NULL,&backing,path,FILE_READ))){
		vdisk_check(false,"MF1 open temp %d",r);
		goto out;
	}
	r=vdisk_create_file(backing,"qcow2",true,false,0,&reply,&status);
	file_unref(backing);
	backing=NULL;
	if(r||status){
		vdisk_check(false,"MF1 attach temp %d",r?r:status);
		goto out;
	}
	if((r=file_open(NULL,&fo,path,FILE_RW))){
		vdisk_check(false,"MF1 reopen temp %d",r);
		goto out_reply;
	}
	corrupt_len=(size_t)MIN((uint64_t)sizeof(corrupt),
		test_runtime_length);
	if(!corrupt_len){
		vdisk_check(false,"MF1 corrupt length");
		goto out_reply;
	}
	memset(corrupt,0xff,corrupt_len);
	if((r=file_pwrite(fo,(off_t)test_runtime_offset,corrupt,corrupt_len))){
		vdisk_check(false,"MF1 corrupt temp %d",r);
		goto out_reply;
	}
	file_unref(fo);
	fo=NULL;
	disk=blk_disk_get_by_name(reply.device);
	if(!disk){
		vdisk_check(false,"MF1 find disk");
		goto out_reply;
	}
	r=blk_read(disk,0,buffer,sizeof(buffer));
	vdisk_check(r==EUCLEAN,"MF1 runtime bio status %d",r);
	blk_disk_put(disk);
	disk=NULL;
out_reply:
	{
		size_t len=0;
		r=vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
		vdisk_check(r==0,"MF1 detach %d",r);
	}
out:
	if(fo)file_unref(fo);
	if(backing)file_unref(backing);
	free(data);
}

static __attribute__((noinline)) void vdisk_test_qcow2_leak(void){
	size_t before=qcow2_live_state_count();
	unsigned rejected=0;
	for(unsigned i=0;i<8;i++){
		vdisk_test_reply reply;
		int status=0;
		int r=vdisk_create_call("bad/l1-out-of-range.qcow2","qcow2",true,
			false,0,&reply,&status);
		if(!r&&status==-EUCLEAN)rejected++;
		else if(!r&&!status){
			size_t len=0;
			(void)vdisk_root_call("Detach",reply.instance,
				reply.generation,true,&len);
		}
	}
	size_t after=qcow2_live_state_count();
	vdisk_check(rejected==8,"MF3 repeated rejects %u",rejected);
	vdisk_check(after==before,
		"MF3 qcow2 state leak before=%llu after=%llu",
		(unsigned long long)before,(unsigned long long)after);
}

static __attribute__((noinline)) void vdisk_test_refcount_budget(
	const vdisk_test_image*image){
#ifdef CONFIG_FULL_SELFTEST
	vdisk_test_reply reply;
	size_t before,after,misses;
	uint64_t budget=16U<<10;
	size_t len=0;
	int status=0,r;
	before=qcow2_validation_refcount_misses();
	qcow2_test_set_validation_limit(budget);
	r=vdisk_create_call(image->rel,image->format,true,false,0,&reply,&status);
	qcow2_test_set_validation_limit(0);
	after=qcow2_validation_refcount_misses();
	misses=after-before;
	vdisk_check(!r&&!status,"S1 refcount budget attach %d",r?r:status);
	vdisk_check(misses>0&&misses<=budget/BLOCK_SECTOR_SIZE,
		"S1 refcount cache misses %llu for budget %llu",
		(unsigned long long)misses,(unsigned long long)budget);
	if(!r&&!status){
		r=vdisk_root_call("Detach",reply.instance,reply.generation,true,&len);
		vdisk_check(r==0,"S1 refcount budget detach %d",r);
	}
#else
	(void)image;
	vdisk_check(true,"S1 validation budget check requires FULL_SELFTEST");
#endif
}

static __attribute__((noinline)) void vdisk_test_range_scaling(void){
	vdisk_test_reply reply;
	size_t len=0;
	int status=0,r;
	if(!test_range_scaled_present){
		vdisk_check(false,"S5 range scale fixture missing");
		return;
	}
	r=vdisk_create_call(test_range_scaled_rel,test_range_scaled_format,true,
		false,0,&reply,&status);
	vdisk_check(!r&&!status,"S5 scaled range attach %d",r?r:status);
	if(!r&&!status){
		r=vdisk_root_call("Detach",reply.instance,reply.generation,true,&len);
		vdisk_check(r==0,"S5 scaled range detach %d",r);
	}
}

static __attribute__((noinline)) void vdisk_test_cache_cap(
	const vdisk_test_image*image){
	vdisk_test_reply reply;
	size_t len=0;
	int status=0,r;
	r=vdisk_create_call(image->rel,image->format,true,false,256U<<20,
		&reply,&status);
	vdisk_check(!r&&status==-EINVAL,"MF5 256MiB cache status %d",
		r?r:status);
	if(!r&&!status){
		len=0;
		(void)vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
	}
	status=0;
	r=vdisk_create_call(image->rel,image->format,true,false,
		VDISK_MAX_CACHE_BYTES,&reply,&status);
	vdisk_check(!r&&!status,"MF5 16MiB cache attach %d",r?r:status);
	vdisk_check(!r&&!status&&reply.cache_bytes>0&&
		reply.cache_bytes<=VDISK_MAX_CACHE_BYTES,
		"MF5 effective cache %llu",
		(unsigned long long)reply.cache_bytes);
	if(!r&&!status){
		len=0;
		r=vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
		vdisk_check(r==0,"MF5 detach %d",r);
	}
}

static __attribute__((noinline)) void vdisk_test_write_reject(
	const vdisk_test_image*image){
	char path[FILE_PATH_MAX];
	file*backing=NULL;
	vdisk_test_reply reply;
	int status=0,r;
	if(!vdisk_fixture_path(image->rel,path,sizeof(path))){
		vdisk_check(false,"SF2 fixture path");
		return;
	}
	if((r=file_open(NULL,&backing,path,FILE_RW))){
		vdisk_check(false,"SF2 open writable %s: %d",image->rel,r);
		return;
	}
	r=vdisk_create_file(backing,"qcow2",false,false,0,&reply,&status);
	vdisk_check(!r&&status==-EROFS,"SF2 qcow2 write status %d",
		r?r:status);
	if(!r&&!status){
		size_t len=0;
		(void)vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
	}
	status=0;
	r=vdisk_create_file(backing,"auto",false,false,0,&reply,&status);
	vdisk_check(!r&&status==-EROFS,"SF2 auto write status %d",
		r?r:status);
	if(!r&&!status){
		size_t len=0;
		(void)vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
	}
	file_unref(backing);
}

static __attribute__((noinline)) void vdisk_test_raw_format(void){
	char path[FILE_PATH_MAX];
	file*backing=NULL;
	vdisk_test_reply reply;
	uint8_t*data=NULL,*readback=NULL;
	size_t size=0,len=0;
	gendisk*disk=NULL;
	int status=0,r;
	if((r=vdisk_fixture_read("bad/raw.bin",&data,&size))){
		vdisk_check(false,"SF8 raw fixture read %d",r);
		return;
	}
	r=vdisk_create_call("bad/raw.bin","raw",true,false,0,&reply,&status);
	vdisk_check(!r&&!status,"SF8 raw attach %d",r?r:status);
	if(r||status)goto out;
	vdisk_check(!strcmp(reply.format,"raw"),"SF8 raw format %s",
		reply.format);
	vdisk_check(reply.capacity==size,"SF8 raw capacity");
	disk=blk_disk_get_by_name(reply.device);
	if(!disk){
		vdisk_check(false,"SF8 raw publish");
	}else if(!(readback=malloc(size))){
		vdisk_check(false,"SF8 raw readback alloc");
	}else{
		r=blk_read(disk,0,readback,size);
		vdisk_check(r==0&&!memcmp(readback,data,size),"SF8 raw readback");
	}
	if(disk){
		blk_disk_put(disk);
		disk=NULL;
	}
	len=0;
	r=vdisk_root_call("Detach",reply.instance,reply.generation,true,&len);
	vdisk_check(r==0,"SF8 raw detach %d",r);
	if(!vdisk_fixture_path("bad/raw.bin",path,sizeof(path))){
		vdisk_check(false,"SF8 raw writable path");
		goto out;
	}
	if(!file_open(NULL,&backing,path,FILE_RW)){
		status=0;
		r=vdisk_create_file(backing,"raw",false,false,0,&reply,&status);
		vdisk_check(!r&&status==-EROFS,"SF8 raw write status %d",
			r?r:status);
		if(!r&&!status){
			len=0;
			(void)vdisk_root_call("Detach",reply.instance,
				reply.generation,true,&len);
		}
		if(backing)file_unref(backing);
		backing=NULL;
	}else{
		vdisk_check(false,"SF8 raw writable open");
	}
out:
	if(disk)blk_disk_put(disk);
	if(backing)file_unref(backing);
	free(readback);
	free(data);
}

static __attribute__((noinline)) void vdisk_test_block_parent(
	const vdisk_test_image*base){
	uint8_t*data=NULL,*padded=NULL;
	size_t size=0,rounded;
	gendisk*ramdisk=NULL;
	file*dir=NULL,*node=NULL;
	vdisk_test_reply reply;
	uint64_t before=0,after=0;
	size_t parent_opens_before=0,parent_opens_after=0;
	int status=0,r;
	if(!base||(r=vdisk_fixture_read(base->rel,&data,&size))){
		vdisk_check(false,"SF7 base fixture read %d",r);
		return;
	}
	rounded=(size+BLOCK_SECTOR_SIZE-1)&~(uint64_t)(BLOCK_SECTOR_SIZE-1);
	if(!(padded=calloc(1,rounded?rounded:BLOCK_SECTOR_SIZE))){
		vdisk_check(false,"SF7 block parent alloc");
		goto out;
	}
	memcpy(padded,data,size);
	if((r=ramdisk_create("vdisk-parent-blk",makedev(241,10),rounded,
	   &ramdisk))){
		vdisk_check(false,"SF7 ramdisk %d",r);
		goto out;
	}
	if((r=blk_write(ramdisk,0,padded,rounded))){
		vdisk_check(false,"SF7 seed %d",r);
		goto out;
	}
	if((r=file_open(NULL,&dir,"/vdisk-fixtures/bad",FILE_READ|FILE_DIR))){
		vdisk_check(false,"SF7 open dir %d",r);
		goto out;
	}
	if((r=file_mknod(dir,&node,"block-node",FILE_BLOCK,0600,
	   makedev(241,10)))){
		vdisk_check(false,"SF7 mknod %d",r);
		goto out;
	}
	(void)vdisk_root_count(&before);
#ifdef CONFIG_FULL_SELFTEST
	parent_opens_before=vdisk_source_test_block_parent_opens();
#endif
	r=vdisk_create_call("bad/block-parent.qcow2","auto",true,false,0,
		&reply,&status);
#ifdef CONFIG_FULL_SELFTEST
	parent_opens_after=vdisk_source_test_block_parent_opens();
#endif
	if(!r&&!status){
		size_t len=0;
		(void)vdisk_root_call("Detach",reply.instance,reply.generation,
			true,&len);
	}
	(void)vdisk_root_count(&after);
	vdisk_check(!r&&status==-EINVAL,"SF7 block parent status %d",
		r?r:status);
	vdisk_check(before==after,"SF7 block parent left no device");
#ifdef CONFIG_FULL_SELFTEST
	vdisk_check(parent_opens_before==parent_opens_after,
		"S4 block parent opened before type rejection");
#endif
out:
	if(node){
		(void)file_remove(node);
		file_unref(node);
	}
	if(dir)file_unref(dir);
	if(ramdisk)del_disk(ramdisk);
	free(padded);
	free(data);
}

static int vdisk_parse_manifest(void){
	uint8_t*data=NULL;
	size_t size=0;
	int r;
	if((r=vdisk_fixture_read("manifest.txt",&data,&size))){
		log_error("cannot read vdisk fixture manifest: %d",r);
		return r;
	}
	char*line=(char*)data;
	while(*line){
		char*newline=strchr(line,'\n');
		if(newline)*newline=0;
		char*fields[24];
		int count=0;
		char*p=line;
		while(*p&&count<24){
			while(*p==' '||*p=='\t'||*p=='\r')p++;
			if(!*p)break;
			fields[count++]=p;
			while(*p&&*p!=' '&&*p!='\t'&&*p!='\r')p++;
			if(*p)*p++=0;
		}
		if(count&&fields[0][0]!='#'){
			if(!strcmp(fields[0],"image")&&count>=7&&
			   test_image_count<VDISK_TEST_MAX_IMAGES){
				vdisk_test_image*img=test_images+test_image_count++;
				memset(img,0,sizeof(*img));
				strlcpy(img->rel,fields[1],sizeof(img->rel));
				strlcpy(img->format,fields[2],sizeof(img->format));
				img->size=strtoull(fields[3],NULL,10);
				strlcpy(img->sha256,fields[4],sizeof(img->sha256));
				img->depth=(unsigned)strtoul(fields[5],NULL,10);
				img->partitions=(unsigned)strtoul(fields[6],NULL,10);
			}else if(!strcmp(fields[0],"snapshots")&&count>=4){
				vdisk_test_image*img=NULL;
				for(size_t i=0;i<test_image_count;i++)
					if(!strcmp(test_images[i].rel,fields[1]))img=test_images+i;
				if(img){
					img->snapshot_count=(size_t)strtoul(fields[2],NULL,10);
					if(img->snapshot_count>VDISK_TEST_MAX_SNAPSHOTS)
						img->snapshot_count=VDISK_TEST_MAX_SNAPSHOTS;
					for(size_t i=0;i<img->snapshot_count&&
					   (int)i+3<count;i++){
						char*part=fields[i+3];
						char*c1=strchr(part,':');
						char*c2=c1?strchr(c1+1,':'):NULL;
						if(!c1||!c2)continue;
						*c1=0;*c2=0;
						img->snapshots[i].id=(uint32_t)strtoul(part,NULL,10);
						strlcpy(img->snapshots[i].id_str,c1+1,
							sizeof(img->snapshots[i].id_str));
						strlcpy(img->snapshots[i].name,c2+1,
							sizeof(img->snapshots[i].name));
					}
				}
			}else if(!strcmp(fields[0],"attach")&&count>=3){
				test_range_scaled_present=true;
				strlcpy(test_range_scaled_rel,fields[1],
					sizeof(test_range_scaled_rel));
				strlcpy(test_range_scaled_format,fields[2],
					sizeof(test_range_scaled_format));
			}else if(!strcmp(fields[0],"runtime")&&count>=4){
				test_runtime_present=true;
				strlcpy(test_runtime_rel,fields[1],
					sizeof(test_runtime_rel));
				test_runtime_offset=strtoull(fields[2],NULL,10);
				test_runtime_length=strtoull(fields[3],NULL,10);
			}else if((!strcmp(fields[0],"reject")||!strcmp(fields[0],"fuzz"))&&
			   count>=4){
				bool fuzz=!strcmp(fields[0],"fuzz");
				vdisk_test_reject*list=fuzz?test_fuzz:test_rejects;
				size_t*list_count=fuzz?&test_fuzz_count:&test_reject_count;
				if(*list_count>=VDISK_TEST_MAX_REJECTS)continue;
				vdisk_test_reject*tc=list+(*list_count)++;
				memset(tc,0,sizeof(*tc));
				strlcpy(tc->rel,fields[1],sizeof(tc->rel));
				strlcpy(tc->format,fields[2],sizeof(tc->format));
				tc->errors=vdisk_parse_errors(fields[3]);
				tc->fuzz=fuzz;
			}
		}
		if(!newline)break;
		line=newline+1;
	}
	free(data);
	return 0;
}

static int vdisk_selftest(void){
	unsigned long fuzz_count=0;
	const vdisk_test_image*v3=NULL,*base=NULL,*refcount_budget=NULL;
	passed=failed=0;
	test_image_count=test_reject_count=test_fuzz_count=0;
	test_runtime_present=false;
	test_runtime_rel[0]=0;
	test_runtime_offset=test_runtime_length=0;
	test_range_scaled_present=false;
	test_range_scaled_rel[0]=test_range_scaled_format[0]=0;
	if(vdisk_parse_manifest())return EIO;
	for(size_t i=0;i<test_image_count;i++){
		const vdisk_test_image*img=test_images+i;
		bool lifecycle=!strcmp(img->rel,"good/v3.qcow2");
		uint64_t cache=lifecycle?1U<<20:0;
		vdisk_test_good(img,NULL,lifecycle,cache);
		if(!strcmp(img->rel,"good/v3.qcow2"))v3=img;
		if(!strcmp(img->rel,"good/base.qcow2"))base=img;
		if(!strcmp(img->rel,"good/refcount-budget.qcow2"))
			refcount_budget=img;
		if(!strcmp(img->rel,"good/v2.qcow2"))vdisk_test_good(img,"qcow2",false,0);
	}
	if(v3){
		vdisk_test_block_source(v3);
		vdisk_test_leaf_args(v3);
		vdisk_test_detach_inflight(v3);
		vdisk_test_cache_cap(v3);
		vdisk_test_write_reject(v3);
	}else vdisk_check(false,"P0 v3 fixture present");
	if(base)vdisk_test_block_parent(base);
	else vdisk_check(false,"SF7 base fixture present");
	if(refcount_budget)vdisk_test_refcount_budget(refcount_budget);
	else vdisk_check(false,"S1 refcount budget fixture present");
	vdisk_test_range_scaling();
	vdisk_test_runtime_error();
	vdisk_test_qcow2_leak();
	vdisk_test_raw_format();
	{
		vdisk_test_reply reply;
		int status=0;
		int r=vdisk_create_call("good/v3.qcow2","vmdk",true,false,0,
			&reply,&status);
		vdisk_check(!r&&status==-EINVAL,"P0 unknown format rejected");
	}
	for(size_t i=0;i<test_reject_count;i++)
		vdisk_test_reject_case(test_rejects+i,false);
	for(size_t i=0;i<test_fuzz_count;i++){
		vdisk_test_reject_case(test_fuzz+i,true);
		fuzz_count++;
	}
	vdisk_check(fuzz_count==72,"P0 fuzz corpus count %lu",fuzz_count);
	uint64_t count=0;
	vdisk_check(!vdisk_root_count(&count)&&count==0,
		"P1 final collection count %llu",(unsigned long long)count);
	log_info("vdisk self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(vdisk,"vdisk","virtual disk framework selftest",
	vdisk_selftest,SELFTEST_EXPLICIT);
