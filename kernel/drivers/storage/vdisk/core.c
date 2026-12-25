/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vdisk"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/vdisk.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/sync.h>
#include<kernel/ipc/ipcbus.h>
#include"vdisk-private.h"

typedef struct vdisk_device{
	gendisk disk;
	request_queue queue;
	vdisk_image*image;
	unsigned slot;
	uint32_t instance;
	uint64_t generation;
	bool in_use;
	bool partscan;
	bool used;
	bool removing;
	unsigned refs;
	char name[FILE_NAME_MAX];
	mutex io_lock;
}vdisk_device;

static vdisk_device vdisk_devices[VDISK_LIMIT];
static mutex vdisk_slots_lock=mutex_initiator("vdisk-slots");
static uint32_t vdisk_next_instance;

static void vdisk_slot_put(vdisk_device*dev){
	if(!dev)return;
	mutex_lock_uninterruptible(&vdisk_slots_lock);
	if(dev->refs)dev->refs--;
	if(!dev->refs&&!__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE))
		dev->in_use=false;
	mutex_unlock(&vdisk_slots_lock);
}

static int vdisk_slot_ref(unsigned slot,vdisk_device**out){
	vdisk_device*dev;
	if(slot>=VDISK_LIMIT||!out)return EINVAL;
	mutex_lock_uninterruptible(&vdisk_slots_lock);
	dev=vdisk_devices+slot;
	if(!dev->in_use||__atomic_load_n(&dev->removing,__ATOMIC_ACQUIRE)||
	   !__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE)){
		mutex_unlock(&vdisk_slots_lock);
		return ENODEV;
	}
	dev->refs++;
	mutex_unlock(&vdisk_slots_lock);
	*out=dev;
	return 0;
}

static int vdisk_slot_lock(unsigned slot,vdisk_device**out){
	vdisk_device*dev;
	int r;
	if((r=vdisk_slot_ref(slot,&dev)))return r;
	mutex_lock_uninterruptible(&dev->io_lock);
	if(__atomic_load_n(&dev->removing,__ATOMIC_ACQUIRE)||
	   !__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE)||!dev->image){
		mutex_unlock(&dev->io_lock);
		vdisk_slot_put(dev);
		return ENODEV;
	}
	*out=dev;
	return 0;
}

static void vdisk_slot_unlock(vdisk_device*dev){
	mutex_unlock(&dev->io_lock);
	vdisk_slot_put(dev);
}

static const vdisk_format*vdisk_format_value(const initdata_item*item){
	return item&&item->value?item->value:NULL;
}

size_t vdisk_format_count(void){
	size_t count=0;
	FOREACH_INITDATA(INITDATA_VDISK_FORMAT,item)
		if(vdisk_format_value(item.data))count++;
	return count;
}

const vdisk_format*vdisk_format_at(size_t index){
	size_t at=0;
	FOREACH_INITDATA(INITDATA_VDISK_FORMAT,item){
		const vdisk_format*fmt=vdisk_format_value(item.data);
		if(fmt&&at++==index)return fmt;
	}
	return NULL;
}

static bool vdisk_format_named(const vdisk_format*fmt,const char*name){
	if(!fmt||!fmt->name||!name||!*name)return false;
	if(!strcasecmp(fmt->name,name))return true;
	for(const char*const*a=fmt->aliases;a&&*a;a++)
		if(!strcasecmp(*a,name))return true;
	return false;
}

const vdisk_format*vdisk_format_find(const char*name){
	if(!name||!*name)return NULL;
	FOREACH_INITDATA(INITDATA_VDISK_FORMAT,item){
		const vdisk_format*fmt=vdisk_format_value(item.data);
		if(vdisk_format_named(fmt,name))return fmt;
	}
	return NULL;
}

int vdisk_probe(vdisk_source*source,const vdisk_format**format,
	unsigned*score){
	const vdisk_format*matched=NULL;
	unsigned best=0;
	int r;
	if(!source||!format)return EINVAL;
	*format=NULL;
	FOREACH_INITDATA(INITDATA_VDISK_FORMAT,item){
		const vdisk_format*fmt=vdisk_format_value(item.data);
		vdisk_probe_result result;
		if(!fmt||!fmt->probe)continue;
		memzero(&result,sizeof(result));
		r=fmt->probe(source,&result);
		if(r==ENOENT)continue;
		if(r)return r==EIO?EINVAL:r;
		if(matched)return EINVAL;
		matched=result.format?result.format:fmt;
		best=result.score?result.score:1;
	}
	if(!matched)return EINVAL;
	*format=matched;
	if(score)*score=best;
	return 0;
}

static int vdisk_options_get(const vdisk_open_options*in,
	vdisk_open_options*out){
	if(!out)return EINVAL;
	if(!in){
		*out=(vdisk_open_options){
			.read_only=true,
			.allow_parent=true,
			.cache_bytes=VDISK_DEFAULT_CACHE_BYTES,
			.max_depth=VDISK_MAX_CHAIN_DEPTH,
		};
		return 0;
	}
	*out=*in;
	if(!out->cache_bytes)out->cache_bytes=VDISK_DEFAULT_CACHE_BYTES;
	if(out->cache_bytes>VDISK_MAX_CACHE_BYTES)return EINVAL;
	if(!out->max_depth)out->max_depth=VDISK_MAX_CHAIN_DEPTH;
	if(out->max_depth>VDISK_MAX_CHAIN_DEPTH)return EINVAL;
	return 0;
}

int vdisk_open_chain_at(vdisk_source*source,const char*format,
	const vdisk_open_options*options,unsigned depth,
	vdisk_source*const*ancestors,unsigned ancestor_count,
	vdisk_image**out){
	const vdisk_format*fmt=NULL;
	vdisk_image*image=NULL;
	vdisk_source*chain[VDISK_MAX_CHAIN_DEPTH+1];
	int r;
	if(!source||!options||!out)return EINVAL;
	*out=NULL;
	if(format&&*format&&strcasecmp(format,"auto")){
		if(!(fmt=vdisk_format_find(format)))return EINVAL;
	}else{
		if((r=vdisk_probe(source,&fmt,NULL)))return r;
	}
	if(!options->read_only&&(!(fmt->capabilities&VDISK_CAP_WRITE)||!fmt->write))
		return EROFS;
	if((r=fmt->open(source,options,&image)))return r;
	if(!image){r=EINVAL;goto fail;}
	image->format=fmt;
	image->source=source;
	image->options=*options;
	image->depth=depth;
	if(!image->logical_block_size)image->logical_block_size=BLOCK_SECTOR_SIZE;
	if(!image->virtual_size||image->virtual_size%BLOCK_SECTOR_SIZE||
	   image->virtual_size>INT64_MAX){r=EINVAL;goto fail;}
	if(image->logical_block_size<BLOCK_SECTOR_SIZE||
	   image->logical_block_size%BLOCK_SECTOR_SIZE||
	   (image->logical_block_size&(image->logical_block_size-1))){
		r=EINVAL;goto fail;
	}
	if(image->cluster_size&&(image->cluster_size<BLOCK_SECTOR_SIZE||
	   (image->cluster_size&(image->cluster_size-1)))){r=EINVAL;goto fail;}
	if(options->read_only)image->read_only=true;
	if(!image->read_only){
		if(!(fmt->capabilities&VDISK_CAP_WRITE)||!fmt->write||
		   !vdisk_source_writable(source)){r=EROFS;goto fail;}
	}else if(!options->read_only){
		r=EROFS;
		goto fail;
	}
	if(image->has_backing){
		if(!options->allow_parent){r=EINVAL;goto fail;}
		if(ancestor_count>=ARRAY_SIZE(chain)){r=EINVAL;goto fail;}
		for(unsigned i=0;i<ancestor_count;i++)chain[i]=ancestors[i];
		chain[ancestor_count]=source;
		if((r=vdisk_chain_resolve(image,options,depth+1,chain,
		   ancestor_count+1)))goto fail;
	}
	*out=image;
	return 0;
fail:
	if(image){
		if(image->parent)vdisk_close(image->parent);
		if(fmt&&fmt->close)fmt->close(image);
		free(image);
	}
	return r;
}

int vdisk_open_chain(vdisk_source*source,const char*format,
	const vdisk_open_options*options,unsigned depth,vdisk_image**out){
	return vdisk_open_chain_at(source,format,options,depth,NULL,0,out);
}

int vdisk_open_source_owned(vdisk_source*source,const char*format,
	const vdisk_open_options*options,unsigned depth,vdisk_image**out){
	vdisk_open_options opts;
	int r;
	if(!source||!out)return EINVAL;
	if((r=vdisk_options_get(options,&opts))){
		vdisk_source_close(source);
		return r;
	}
	r=vdisk_open_chain_at(source,format,&opts,depth,NULL,0,out);
	if(r)vdisk_source_close(source);
	return r;
}

int vdisk_open_source(vdisk_source*source,const char*format,
	const vdisk_open_options*options,vdisk_image**out){
	return vdisk_open_source_owned(source,format,options,0,out);
}

int vdisk_open_file(file*fo,const char*format,
	const vdisk_open_options*options,vdisk_image**out){
	vdisk_open_options opts;
	vdisk_source*source=NULL;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if((r=vdisk_options_get(options,&opts)))return r;
	if((r=vdisk_source_open_file(fo,!opts.read_only,&source)))return r;
	return vdisk_open_source_owned(source,format,&opts,0,out);
}

void vdisk_close(vdisk_image*image){
	const vdisk_format*fmt;
	vdisk_source*source;
	if(!image)return;
	if(image->parent)vdisk_close(image->parent);
	fmt=image->format;
	source=image->source;
	if(fmt&&fmt->close)fmt->close(image);
	if(source)vdisk_source_close(source);
	free(image);
}

unsigned vdisk_chain_depth(const vdisk_image*image){
	unsigned depth=0;
	for(const vdisk_image*at=image;at&&at->parent;at=at->parent)depth++;
	return depth;
}

int vdisk_read(vdisk_image*image,uint64_t offset,void*buff,size_t length){
	if(!image||(!buff&&length))return EINVAL;
	if(offset>image->virtual_size||
	   length>image->virtual_size-offset)return EINVAL;
	while(length){
		vdisk_map map;
		uint64_t chunk;
		int r;
		memzero(&map,sizeof(map));
		if((r=image->format->map(image,offset,&map)))return r;
		if(!map.length||map.length>image->virtual_size-offset)
			return EUCLEAN;
		chunk=MIN((uint64_t)length,map.length);
		switch(map.type){
			case VDISK_MAP_UNALLOCATED:
				if(image->parent){
					uint64_t parent_len=0;
					if(offset<image->parent->virtual_size){
						parent_len=MIN(chunk,
							image->parent->virtual_size-offset);
						if((r=vdisk_read(image->parent,offset,buff,
						   (size_t)parent_len)))return r;
					}
					if(parent_len<chunk)memset((uint8_t*)buff+
						(size_t)parent_len,0,(size_t)(chunk-parent_len));
				}else memset(buff,0,(size_t)chunk);
				break;
			case VDISK_MAP_ZERO:
				memset(buff,0,(size_t)chunk);
				break;
			case VDISK_MAP_DATA:
				if((r=vdisk_source_read(image->source,map.offset,
				   buff,(size_t)chunk)))return r;
				break;
			case VDISK_MAP_COMPRESSED:
				if(!image->format->read)return ENOTSUP;
				if((r=image->format->read(image,offset,buff,
				   (size_t)chunk)))return r;
				break;
			default:
				return EUCLEAN;
		}
		offset+=chunk;
		buff=(uint8_t*)buff+(size_t)chunk;
		length-=(size_t)chunk;
	}
	return 0;
}

int vdisk_write(vdisk_image*image,uint64_t offset,const void*buff,
	size_t length){
	if(!image||(!buff&&length))return EINVAL;
	if(offset>image->virtual_size||
	   length>image->virtual_size-offset)return EINVAL;
	if(image->read_only||!image->format->write||
	   !vdisk_source_writable(image->source))return EROFS;
	return image->format->write(image,offset,buff,length);
}

int vdisk_flush(vdisk_image*image){
	int r=0;
	if(!image)return EINVAL;
	if(image->format->flush&&(r=image->format->flush(image)))return r;
	if((r=vdisk_source_flush(image->source)))return r;
	if(image->parent)return vdisk_flush(image->parent);
	return 0;
}

int vdisk_inspect(vdisk_image*image,vdisk_info*info){
	int r;
	if(!image||!info)return EINVAL;
	memzero(info,sizeof(*info));
	strlcpy(info->format,image->format->name,sizeof(info->format));
	info->virtual_size=image->virtual_size;
	info->logical_block_size=image->logical_block_size;
	info->cluster_size=image->cluster_size;
	info->read_only=image->read_only;
	info->has_backing=image->has_backing;
	strlcpy(info->backing_file,image->backing_file,sizeof(info->backing_file));
	strlcpy(info->backing_format,image->backing_format,
		sizeof(info->backing_format));
	info->chain_depth=vdisk_chain_depth(image);
	info->cache_bytes=image->options.cache_bytes;
	if(image->format->inspect&&(r=image->format->inspect(image,info)))return r;
	return 0;
}

static int vdisk_block_submit_locked(vdisk_device*dev,bio*b){
	vdisk_image*image;
	uint64_t offset;
	int r=0;
	if(!__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE)||
	   !(image=dev->image))return ENODEV;
	if(b->sector>UINT64_MAX/BLOCK_SECTOR_SIZE)return EOVERFLOW;
	offset=b->sector*BLOCK_SECTOR_SIZE;
	if(offset>image->virtual_size||b->bytes>image->virtual_size-offset)
		return EIO;
	if(b->op==BIO_WRITE){
		if(image->read_only)return EROFS;
		for(size_t i=0;!r&&i<b->vec_count;i++){
			if(!b->vecs[i].data||!b->vecs[i].len)return EINVAL;
			r=vdisk_write(image,offset,b->vecs[i].data,b->vecs[i].len);
			offset+=b->vecs[i].len;
		}
		return r;
	}
	if(b->op!=BIO_READ)return ENOTSUP;
	for(size_t i=0;!r&&i<b->vec_count;i++){
		if(!b->vecs[i].data||!b->vecs[i].len)return EINVAL;
		r=vdisk_read(image,offset,b->vecs[i].data,b->vecs[i].len);
		offset+=b->vecs[i].len;
	}
	return r;
}

static int vdisk_block_submit(gendisk*d,bio*b){
	vdisk_device*dev=d?d->private:NULL;
	int r;
	if(unlikely(!b))return EINVAL;
	if(unlikely(!dev)){bio_endio(b,EINVAL);return 0;}
	mutex_lock_uninterruptible(&dev->io_lock);
	r=vdisk_block_submit_locked(dev,b);
	mutex_unlock(&dev->io_lock);
	bio_endio(b,r);
	return 0;
}

static int vdisk_block_flush(gendisk*d){
	vdisk_device*dev=d?d->private:NULL;
	int r;
	if(unlikely(!dev))return EINVAL;
	mutex_lock_uninterruptible(&dev->io_lock);
	if(!__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE)||!dev->image)r=ENODEV;
	else r=vdisk_flush(dev->image);
	mutex_unlock(&dev->io_lock);
	return r;
}

static int vdisk_block_reset(gendisk*d,bool extended_verify){
	vdisk_device*dev=d?d->private:NULL;
	int r=0;
	if(unlikely(!dev))return EINVAL;
	mutex_lock_uninterruptible(&dev->io_lock);
	if(!__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE)||!dev->image)r=ENODEV;
	else if(extended_verify&&d->capacity!=dev->image->virtual_size/
	   BLOCK_SECTOR_SIZE)r=EIO;
	mutex_unlock(&dev->io_lock);
	return r;
}

/* The disk of the image itself, then those of the images it differs from. */
static int vdisk_lower(gendisk*d,unsigned index,gendisk**lower){
	vdisk_device*dev=d->private;
	int r=ENOENT;
	mutex_lock_uninterruptible(&dev->io_lock);
	vdisk_image*image=__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE)?dev->image:NULL;
	/* Detached meanwhile: its disks are unknown, not absent. */
	if(!image&&!index)r=ENODEV;
	while(image&&index--)image=image->parent;
	if(image)r=image->source&&(*lower=blk_disk_get_by_file(image->source->file))?0:ENODEV;
	mutex_unlock(&dev->io_lock);
	return r;
}

static const block_device_operations vdisk_block_ops={
	.lower=vdisk_lower,
	.submit=vdisk_block_submit,
	.flush=vdisk_block_flush,
	.reset=vdisk_block_reset,
};

int vdisk_device_create(file*backing,const char*format,bool read_only,
	bool partscan,uint64_t cache_bytes,struct vdisk_device_result*out){
	vdisk_open_options opts;
	vdisk_image*image=NULL;
	vdisk_device*dev;
	unsigned slot;
	uint32_t instance;
	int r;
	if(!backing||!out)return EINVAL;
	memzero(out,sizeof(*out));
	opts=(vdisk_open_options){
		.read_only=read_only,
		.allow_parent=true,
		.cache_bytes=cache_bytes?cache_bytes:VDISK_DEFAULT_CACHE_BYTES,
		.max_depth=VDISK_MAX_CHAIN_DEPTH,
	};
	if(opts.cache_bytes>VDISK_MAX_CACHE_BYTES)return EINVAL;
	if((r=vdisk_open_file(backing,format&&*format?format:"auto",
	   &opts,&image)))return r;
	mutex_lock_uninterruptible(&vdisk_slots_lock);
	for(slot=0;slot<VDISK_LIMIT&&vdisk_devices[slot].in_use;slot++);
	if(slot==VDISK_LIMIT){
		mutex_unlock(&vdisk_slots_lock);
		vdisk_close(image);
		return ENOSPC;
	}
	dev=vdisk_devices+slot;
	memzero(dev,sizeof(*dev));
	dev->in_use=true;
	dev->slot=slot;
	dev->partscan=partscan;
	mutex_init(&dev->io_lock,"vdisk-device");
	blk_queue_init(&dev->queue);
	instance=__atomic_add_fetch(&vdisk_next_instance,1,__ATOMIC_RELAXED);
	if(!instance)instance=__atomic_add_fetch(&vdisk_next_instance,1,
		__ATOMIC_RELAXED);
	dev->instance=instance;
	dev->generation=1;
	snprintf(dev->name,sizeof(dev->name),"vdisk%02u",slot);
	strlcpy(dev->disk.name,dev->name,sizeof(dev->disk.name));
	dev->disk.dev=makedev(VDISK_MAJOR,slot*256U);
	dev->disk.capacity=image->virtual_size/BLOCK_SECTOR_SIZE;
	dev->disk.logical_block_size=image->logical_block_size;
	dev->disk.physical_block_size=image->logical_block_size;
	dev->disk.read_only=image->read_only;
	dev->disk.queue=&dev->queue;
	dev->disk.ops=&vdisk_block_ops;
	dev->disk.private=dev;
	dev->disk.no_partition_scan=!partscan;
	dev->image=image;
	__atomic_store_n(&dev->used,true,__ATOMIC_RELEASE);
	mutex_unlock(&vdisk_slots_lock);
	if((r=add_disk(&dev->disk))){
		mutex_lock_uninterruptible(&dev->io_lock);
		__atomic_store_n(&dev->removing,true,__ATOMIC_RELEASE);
		__atomic_store_n(&dev->used,false,__ATOMIC_RELEASE);
		dev->image=NULL;
		dev->name[0]=0;
		mutex_unlock(&dev->io_lock);
		mutex_lock_uninterruptible(&vdisk_slots_lock);
		if(!dev->refs)dev->in_use=false;
		mutex_unlock(&vdisk_slots_lock);
		vdisk_close(image);
		return r;
	}
	memzero(out,sizeof(*out));
	out->slot=slot;
	out->instance=dev->instance;
	out->generation=dev->generation;
	strlcpy(out->name,dev->name,sizeof(out->name));
	strlcpy(out->format,image->format->name,sizeof(out->format));
	out->capacity=image->virtual_size;
	out->logical_block_size=image->logical_block_size;
	out->read_only=image->read_only;
	out->partscan=partscan;
	{
		vdisk_info info;
		if(!vdisk_inspect(image,&info)){
			out->chain_depth=info.chain_depth;
			out->cache_bytes=info.cache_bytes;
		}else{
			out->chain_depth=vdisk_chain_depth(image);
			out->cache_bytes=opts.cache_bytes;
		}
	}
	vdisk_object_configured(slot);
	log_info("%s: %s, %llu bytes, %s",dev->name,image->format->name,
		(unsigned long long)image->virtual_size,
		image->read_only?"read-only":"read-write");
	return 0;
}

int vdisk_device_find_instance(uint32_t instance,unsigned*slot){
	if(!slot||!instance)return EINVAL;
	mutex_lock_uninterruptible(&vdisk_slots_lock);
	for(unsigned i=0;i<VDISK_LIMIT;i++){
		vdisk_device*dev=vdisk_devices+i;
		if(!dev->in_use)continue;
		if(__atomic_load_n(&dev->removing,__ATOMIC_ACQUIRE))continue;
		if(!__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE))continue;
		if(dev->instance==instance){
			*slot=i;
			mutex_unlock(&vdisk_slots_lock);
			return 0;
		}
	}
	mutex_unlock(&vdisk_slots_lock);
	return ENODEV;
}

static int vdisk_device_validate_locked(vdisk_device*dev,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation){
	if(!dev||__atomic_load_n(&dev->removing,__ATOMIC_ACQUIRE)||
	   !__atomic_load_n(&dev->used,__ATOMIC_ACQUIRE)||!dev->image)
		return ENODEV;
	if(check_instance&&dev->instance!=instance)return ESTALE;
	if(check_generation&&dev->generation!=generation)return ESTALE;
	return 0;
}

int vdisk_device_info_get(unsigned slot,struct vdisk_device_info*out){
	vdisk_device*dev;
	vdisk_info info;
	int r;
	if(slot>=VDISK_LIMIT||!out)return EINVAL;
	memzero(out,sizeof(*out));
	if((r=vdisk_slot_lock(slot,&dev)))return r;
	if((r=vdisk_device_validate_locked(dev,0,0,false,false)))goto done;
	if((r=vdisk_inspect(dev->image,&info)))goto done;
	out->slot=slot;
	out->instance=dev->instance;
	out->generation=dev->generation;
	strlcpy(out->name,dev->name,sizeof(out->name));
	strlcpy(out->format,info.format,sizeof(out->format));
	out->capacity=info.virtual_size;
	out->logical_block_size=info.logical_block_size;
	out->cluster_size=info.cluster_size;
	out->read_only=info.read_only;
	out->partscan=dev->partscan;
	out->dirty=info.dirty;
	out->chain_depth=info.chain_depth;
	strlcpy(out->backing_file,info.backing_file,sizeof(out->backing_file));
	strlcpy(out->backing_format,info.backing_format,
		sizeof(out->backing_format));
	out->cache_bytes=info.cache_bytes;
done:
	vdisk_slot_unlock(dev);
	return r;
}

static int vdisk_write_backing_map(ipcbus_writer*w,const vdisk_info*info){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"present");ipcbus_write_bool(w,info->has_backing);
	ipcbus_write_key(w,"file");
	if(info->has_backing&&info->backing_file[0])
		ipcbus_write_string(w,info->backing_file);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"format");
	if(info->has_backing&&info->backing_format[0])
		ipcbus_write_string(w,info->backing_format);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"depth");ipcbus_write_int(w,info->chain_depth);
	ipcbus_write_map_end(w);
	return w->error;
}

static int vdisk_write_chain_array(ipcbus_writer*w,const vdisk_image*image){
	ipcbus_write_array_begin(w);
	for(const vdisk_image*at=image;at;at=at->parent){
		const char*path=vdisk_source_path(at->source);
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"depth");ipcbus_write_int(w,at->depth);
		ipcbus_write_key(w,"format");ipcbus_write_string(w,at->format->name);
		ipcbus_write_key(w,"file");
		if(path&&path[0])ipcbus_write_string(w,path);
		else ipcbus_write_null(w);
		ipcbus_write_key(w,"read_only");ipcbus_write_bool(w,at->read_only);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int vdisk_write_snapshots_array(ipcbus_writer*w,const vdisk_info*info){
	if(info->snapshot_count&&!info->snapshots)return EUCLEAN;
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<info->snapshot_count;i++){
		const vdisk_snapshot*sn=info->snapshots+i;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"id");ipcbus_write_int(w,sn->id);
		ipcbus_write_key(w,"id_str");
		if(sn->id_str)ipcbus_write_string(w,sn->id_str);
		else ipcbus_write_null(w);
		ipcbus_write_key(w,"name");
		if(sn->name)ipcbus_write_string(w,sn->name);
		else ipcbus_write_null(w);
		ipcbus_write_key(w,"vm_state_size");
		ipcbus_write_int(w,(int64_t)sn->vm_state_size);
		ipcbus_write_key(w,"disk_size");
		ipcbus_write_int(w,(int64_t)sn->disk_size);
		ipcbus_write_key(w,"date_sec");ipcbus_write_int(w,sn->date_sec);
		ipcbus_write_key(w,"date_nsec");ipcbus_write_int(w,sn->date_nsec);
		ipcbus_write_key(w,"vm_clock_nsec");
		ipcbus_write_int(w,(int64_t)sn->vm_clock_nsec);
		ipcbus_write_key(w,"icount");ipcbus_write_int(w,(int64_t)sn->icount);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int vdisk_device_inspect_locked(ipcbus_writer*w,vdisk_device*dev){
	vdisk_info info;
	char path[256];
	int r;
	if((r=vdisk_inspect(dev->image,&info)))return r;
	snprintf(path,sizeof(path),"%s/%s",VDISK_OBJECT_PATH,dev->name);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"path");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"device");ipcbus_write_string(w,dev->name);
	ipcbus_write_key(w,"instance");ipcbus_write_int(w,dev->instance);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,dev->generation);
	ipcbus_write_key(w,"format");ipcbus_write_string(w,info.format);
	ipcbus_write_key(w,"capacity");ipcbus_write_int(w,(int64_t)info.virtual_size);
	ipcbus_write_key(w,"logical_block_size");
	ipcbus_write_int(w,info.logical_block_size);
	ipcbus_write_key(w,"cluster_size");ipcbus_write_int(w,info.cluster_size);
	ipcbus_write_key(w,"read_only");ipcbus_write_bool(w,info.read_only);
	ipcbus_write_key(w,"partscan");ipcbus_write_bool(w,dev->partscan);
	ipcbus_write_key(w,"chain_depth");ipcbus_write_int(w,info.chain_depth);
	ipcbus_write_key(w,"cache_bytes");ipcbus_write_int(w,(int64_t)info.cache_bytes);
	ipcbus_write_key(w,"dirty");ipcbus_write_bool(w,info.dirty);
	ipcbus_write_key(w,"backing");vdisk_write_backing_map(w,&info);
	ipcbus_write_key(w,"chain");vdisk_write_chain_array(w,dev->image);
	ipcbus_write_key(w,"snapshots");vdisk_write_snapshots_array(w,&info);
	ipcbus_write_map_end(w);
	return w->error;
}

int vdisk_device_inspect_write(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation,
	ipcbus_writer*w){
	vdisk_device*dev;
	int r;
	if(slot>=VDISK_LIMIT||!w)return EINVAL;
	if((r=vdisk_slot_lock(slot,&dev)))return r;
	r=vdisk_device_validate_locked(dev,instance,generation,
		check_instance,check_generation);
	if(!r)r=vdisk_device_inspect_locked(w,dev);
	vdisk_slot_unlock(dev);
	return r;
}

int vdisk_device_backing_write(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation,
	ipcbus_writer*w){
	vdisk_device*dev;
	vdisk_info info;
	int r;
	if(slot>=VDISK_LIMIT||!w)return EINVAL;
	if((r=vdisk_slot_lock(slot,&dev)))return r;
	r=vdisk_device_validate_locked(dev,instance,generation,
		check_instance,check_generation);
	if(!r)r=vdisk_inspect(dev->image,&info);
	if(!r)r=vdisk_write_backing_map(w,&info);
	vdisk_slot_unlock(dev);
	return r;
}

int vdisk_device_chain_write(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation,
	ipcbus_writer*w){
	vdisk_device*dev;
	int r;
	if(slot>=VDISK_LIMIT||!w)return EINVAL;
	if((r=vdisk_slot_lock(slot,&dev)))return r;
	r=vdisk_device_validate_locked(dev,instance,generation,
		check_instance,check_generation);
	if(!r)r=vdisk_write_chain_array(w,dev->image);
	vdisk_slot_unlock(dev);
	return r;
}

int vdisk_device_snapshots_write(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation,
	ipcbus_writer*w){
	vdisk_device*dev;
	vdisk_info info;
	int r;
	if(slot>=VDISK_LIMIT||!w)return EINVAL;
	if((r=vdisk_slot_lock(slot,&dev)))return r;
	r=vdisk_device_validate_locked(dev,instance,generation,
		check_instance,check_generation);
	if(!r)r=vdisk_inspect(dev->image,&info);
	if(!r)r=vdisk_write_snapshots_array(w,&info);
	vdisk_slot_unlock(dev);
	return r;
}

int vdisk_device_flush_slot(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation){
	vdisk_device*dev;
	int r;
	if(slot>=VDISK_LIMIT)return EINVAL;
	if((r=vdisk_slot_lock(slot,&dev)))return r;
	r=vdisk_device_validate_locked(dev,instance,generation,
		check_instance,check_generation);
	if(!r)r=vdisk_flush(dev->image);
	vdisk_slot_unlock(dev);
	return r;
}

int vdisk_device_detach_slot(unsigned slot,uint32_t instance,
	uint64_t generation,bool check_instance,bool check_generation){
	vdisk_device*dev;
	vdisk_image*image;
	int r;
	if(slot>=VDISK_LIMIT)return EINVAL;
	if((r=vdisk_slot_ref(slot,&dev)))return r;
	mutex_lock_uninterruptible(&dev->io_lock);
	r=vdisk_device_validate_locked(dev,instance,generation,
		check_instance,check_generation);
	if(!r)__atomic_store_n(&dev->removing,true,__ATOMIC_RELEASE);
	mutex_unlock(&dev->io_lock);
	if(r){
		vdisk_slot_put(dev);
		return r;
	}
	if((r=del_disk(&dev->disk))){
		mutex_lock_uninterruptible(&dev->io_lock);
		__atomic_store_n(&dev->removing,false,__ATOMIC_RELEASE);
		mutex_unlock(&dev->io_lock);
		vdisk_slot_put(dev);
		return r;
	}
	mutex_lock_uninterruptible(&dev->io_lock);
	image=dev->image;
	dev->image=NULL;
	__atomic_store_n(&dev->used,false,__ATOMIC_RELEASE);
	dev->generation++;
	mutex_unlock(&dev->io_lock);
	vdisk_object_unconfigured(slot);
	if(image)vdisk_close(image);
	vdisk_slot_put(dev);
	return 0;
}
