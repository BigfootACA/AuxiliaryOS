/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "zram"
#include<defines.h>
#include<compress.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/page.h>
#include<kernel/storage/zram.h>

#define ZRAM_PAGE_SECTORS (PAGE_SIZE/BLOCK_SECTOR_SIZE)
#define ZRAM_SLOT_USED BIT(0)
#define ZRAM_SLOT_SAME BIT(1)
#define ZRAM_SLOT_HUGE BIT(2)

typedef struct zram_slot{
	uint32_t flags;
	uint32_t size;
	size_t offset;
	uint64_t fill;
}zram_slot;

struct zram_device{
	gendisk disk;
	request_queue queue;
	spinlock lock;
	zram_slot*slots;
	uint8_t*pool;
	uint8_t*compress_buffer;
	uint8_t*read_buffer;
	compressor_stream*compress_stream;
	compressor_stream*decompress_stream;
	compressor*codec;
	bool decompress_ready;
	size_t pages,used_pages,pool_size,resident_bytes,mem_limit;
	zram_stats stats;
};

static bool zram_same_page(const uint8_t*data,uint64_t*fill){
	uint64_t value;
	if(PAGE_SIZE%sizeof(value))return false;
	memcpy(&value,data,sizeof(value));
	for(size_t off=sizeof(value);off<PAGE_SIZE;off+=sizeof(value)){
		uint64_t current;
		memcpy(&current,data+off,sizeof(current));
		if(current!=value)return false;
	}
	*fill=value;
	return true;
}

static void zram_fill_page(void*data,uint64_t fill){
	for(size_t off=0;off<PAGE_SIZE;off+=sizeof(fill))
		memcpy((uint8_t*)data+off,&fill,sizeof(fill));
}

static int zram_pool_find_locked(zram_device*z,size_t index,size_t size,
	size_t*offset){
	size_t candidate=0;
	if(!size||size>z->pool_size)return ENOSPC;
	for(;;){
		if(candidate>z->pool_size-size)return ENOSPC;
		for(size_t i=0;i<z->pages;i++){
			zram_slot*slot=&z->slots[i];
			if(i==index||!(slot->flags&ZRAM_SLOT_USED)||!slot->size)
				continue;
			if(candidate+size<=slot->offset||
				slot->offset+slot->size<=candidate)
				continue;
			candidate=slot->offset+slot->size;
			goto retry;
		}
		*offset=candidate;
		return 0;
retry:
		;
	}
}

static void zram_pool_compact_locked(zram_device*z,size_t index){
	size_t next=0;
	for(;;){
		zram_slot*best=NULL;
		for(size_t i=0;i<z->pages;i++){
			zram_slot*slot=&z->slots[i];
			if(i==index||!(slot->flags&ZRAM_SLOT_USED)||!slot->size||
				slot->offset<next)
				continue;
			if(!best||slot->offset<best->offset)best=slot;
		}
		if(!best)break;
		if(best->offset!=next){
			memmove(z->pool+next,z->pool+best->offset,best->size);
			best->offset=next;
		}
		next+=best->size;
	}
}

static int zram_pool_alloc_locked(zram_device*z,size_t index,size_t size,
	size_t*offset){
	size_t used=0;
	int r=zram_pool_find_locked(z,index,size,offset);
	if(!r)return 0;
	for(size_t i=0;i<z->pages;i++)
		if(i!=index&&(z->slots[i].flags&ZRAM_SLOT_USED))
			used+=z->slots[i].size;
	if(size>z->pool_size-used)return ENOSPC;
	zram_pool_compact_locked(z,index);
	return zram_pool_find_locked(z,index,size,offset);
}

static void zram_slot_drop_locked(zram_device*z,zram_slot*slot){
	if(!(slot->flags&ZRAM_SLOT_USED))return;
	if(z->stats.orig_data_size>=PAGE_SIZE)z->stats.orig_data_size-=PAGE_SIZE;
	if(z->stats.compr_data_size>=slot->size)z->stats.compr_data_size-=slot->size;
	if(z->stats.pages_stored)z->stats.pages_stored--;
	if(slot->flags&ZRAM_SLOT_SAME){
		if(z->stats.same_pages)z->stats.same_pages--;
	}else if(slot->flags&ZRAM_SLOT_HUGE){
		if(z->stats.huge_pages)z->stats.huge_pages--;
	}
	if(z->used_pages)z->used_pages--;
	memzero(slot,sizeof(*slot));
}

static int zram_stream_compress_locked(zram_device*z,const void*data,size_t*size){
	compressor_io io={.input=data,.input_size=PAGE_SIZE,
		.output=z->compress_buffer,.output_size=PAGE_SIZE};
	compressor_step step;
	int r;
	if(!z->compress_stream)return ENOTSUP;
	if((r=compressor_stream_reset(z->compress_stream)))return r;
	for(;;){
		r=compressor_stream_process(z->compress_stream,&io,&step);
		if(r)return r;
		if(step==COMPRESSOR_STEP_DONE){
			*size=io.output_used;
			return 0;
		}
		if(step==COMPRESSOR_STEP_OUTPUT)return ENOSPC;
		if(step==COMPRESSOR_STEP_INPUT){
			r=compressor_stream_finish(z->compress_stream,&io,&step);
			if(r)return r;
			if(step==COMPRESSOR_STEP_DONE){
				*size=io.output_used;
				return 0;
			}
			return step==COMPRESSOR_STEP_OUTPUT?ENOSPC:EIO;
		}
		if(step!=COMPRESSOR_STEP_MORE)return EIO;
	}
}

static int zram_stream_decompress_locked(zram_device*z,const void*data,
	size_t size,void*out){
	compressor_io io={.input=data,.input_size=size,.output=out,.output_size=PAGE_SIZE};
	compressor_step step;
	int r;
	if(!z->decompress_stream||!z->decompress_ready)return ENOTSUP;
	if((r=compressor_stream_reset(z->decompress_stream)))return r;
	for(;;){
		r=compressor_stream_process(z->decompress_stream,&io,&step);
		if(r)return r;
		if(step==COMPRESSOR_STEP_DONE)
			return io.output_used==PAGE_SIZE?0:EBADMSG;
		if(step==COMPRESSOR_STEP_OUTPUT)return EFBIG;
		if(step==COMPRESSOR_STEP_INPUT){
			r=compressor_stream_finish(z->decompress_stream,&io,&step);
			if(r)return r;
			if(step==COMPRESSOR_STEP_DONE)
				return io.output_used==PAGE_SIZE?0:EBADMSG;
			return step==COMPRESSOR_STEP_OUTPUT?EFBIG:EBADMSG;
		}
		if(step!=COMPRESSOR_STEP_MORE)return EIO;
	}
}

static int zram_store_locked(zram_device*z,size_t index,const void*data){
	zram_slot*slot;
	uint64_t fill;
	size_t size=0;
	uint32_t flags;
	int r;
	if(index>=z->pages||!data)return EINVAL;
	slot=&z->slots[index];
	if(zram_same_page(data,&fill)){
		zram_slot_drop_locked(z,slot);
		slot->flags=ZRAM_SLOT_USED|ZRAM_SLOT_SAME;
		slot->fill=fill;
		slot->size=0;
		z->used_pages++;
		z->stats.orig_data_size+=PAGE_SIZE;
		z->stats.pages_stored++;
		z->stats.same_pages++;
		z->stats.mem_used_total+=0;
		z->stats.mem_used_max=MAX(z->stats.mem_used_max,z->stats.mem_used_total);
		return 0;
	}
	r=zram_stream_compress_locked(z,data,&size);
	if(r==EFBIG||r==ENOSPC){
		size=PAGE_SIZE;
		flags=ZRAM_SLOT_USED|ZRAM_SLOT_HUGE;
	}else if(r)return r;
	else if(size>=PAGE_SIZE){
		size=PAGE_SIZE;
		flags=ZRAM_SLOT_USED|ZRAM_SLOT_HUGE;
	}else flags=ZRAM_SLOT_USED;
	if(size>PAGE_SIZE)return EFBIG;
	if(z->mem_limit<z->resident_bytes)return ENOSPC;
	{
		size_t offset;
		r=zram_pool_alloc_locked(z,index,size,&offset);
		if(r)return r;
		memcpy(z->pool+offset,
			(flags&ZRAM_SLOT_HUGE)?data:z->compress_buffer,size);
		zram_slot_drop_locked(z,slot);
		slot->flags=flags;
		slot->size=(uint32_t)size;
		slot->offset=offset;
	}
	z->used_pages++;
	z->stats.orig_data_size+=PAGE_SIZE;
	z->stats.compr_data_size+=size;
	z->stats.pages_stored++;
	if(flags&ZRAM_SLOT_HUGE)z->stats.huge_pages++;
	return 0;
}

static int zram_read_locked(zram_device*z,size_t index,void*data){
	zram_slot*slot;
	if(index>=z->pages||!data)return EINVAL;
	slot=&z->slots[index];
	if(!(slot->flags&ZRAM_SLOT_USED)){
		memzero(data,PAGE_SIZE);
		return 0;
	}
	if(slot->flags&ZRAM_SLOT_SAME){
		zram_fill_page(data,slot->fill);
		return 0;
	}
	if(slot->flags&ZRAM_SLOT_HUGE){
		memcpy(data,z->pool+slot->offset,PAGE_SIZE);
		return 0;
	}
	return zram_stream_decompress_locked(z,z->pool+slot->offset,slot->size,data);
}

static int zram_copy_from_bio(const bio*b,size_t offset,void*out,size_t len){
	size_t skip=offset,copied=0;
	if(!b||!out||offset> b->bytes||len>b->bytes-offset)return EINVAL;
	for(size_t i=0;i<b->vec_count&&copied<len;i++){
		bio_vec*vec=&b->vecs[i];
		if(skip>=vec->len){skip-=vec->len;continue;}
		size_t n=MIN(vec->len-skip,len-copied);
		memcpy((uint8_t*)out+copied,(uint8_t*)bio_vec_data(vec)+skip,n);
		copied+=n,skip=0;
	}
	return copied==len?0:EIO;
}

static int zram_copy_to_bio(const bio*b,size_t offset,const void*in,size_t len){
	size_t skip=offset,copied=0;
	if(!b||!in||offset>b->bytes||len>b->bytes-offset)return EINVAL;
	for(size_t i=0;i<b->vec_count&&copied<len;i++){
		bio_vec*vec=&b->vecs[i];
		if(skip>=vec->len){skip-=vec->len;continue;}
		size_t n=MIN(vec->len-skip,len-copied);
		memcpy((uint8_t*)bio_vec_data(vec)+skip,(const uint8_t*)in+copied,n);
		copied+=n,skip=0;
	}
	return copied==len?0:EIO;
}

static int zram_submit(gendisk*d,bio*b){
	zram_device*z=d?d->private:NULL;
	size_t pages,index;
	int r=0;
	if(!z||!b)return EINVAL;
	if(b->sector%ZRAM_PAGE_SECTORS||b->bytes%PAGE_SIZE){
		spinlock_lock(&z->lock);
		z->stats.invalid_io++;
		spinlock_unlock(&z->lock);
		bio_endio(b,EINVAL);
		return 0;
	}
	index=(size_t)(b->sector/ZRAM_PAGE_SECTORS);
	pages=b->bytes/PAGE_SIZE;
	if(index>z->pages||pages>z->pages-index){
		bio_endio(b,EIO);
		return 0;
	}
	spinlock_lock(&z->lock);
	for(size_t i=0;i<pages&&!r;i++){
		if(b->op==BIO_WRITE){
			r=zram_copy_from_bio(b,i*PAGE_SIZE,z->read_buffer,PAGE_SIZE);
			if(!r)r=zram_store_locked(z,index+i,z->read_buffer);
		}else{
			r=zram_read_locked(z,index+i,z->read_buffer);
			if(!r)r=zram_copy_to_bio(b,i*PAGE_SIZE,z->read_buffer,PAGE_SIZE);
		}
	}
	if(r){
		if(b->op==BIO_WRITE)z->stats.failed_writes++;
		else z->stats.failed_reads++;
	}
	spinlock_unlock(&z->lock);
	bio_endio(b,r);
	return 0;
}

static int zram_flush(gendisk*d){
	(void)d;
	return 0;
}

static int zram_reset_io(gendisk*d,bool extended_verify){
	(void)extended_verify;
	return d&&d->private?0:EINVAL;
}

static const block_device_operations zram_ops={
	.submit=zram_submit,
	.flush=zram_flush,
	.reset=zram_reset_io,
};

static int zram_streams_init(zram_device*z){
	compressor_options opts;
	int r;
	z->codec=compressor_get_by_name("zlib");
	if(!z->codec)return ENOTSUP;
	if((r=compressor_options_init(z->codec,&opts)))return r;
	opts.output_limit=PAGE_SIZE;
	if((r=compressor_stream_open(z->codec,COMPRESSOR_OP_COMPRESS,
		&opts,&z->compress_stream)))return r;
	if((r=compressor_stream_open(z->codec,COMPRESSOR_OP_DECOMPRESS,
		&opts,&z->decompress_stream))){
		compressor_stream_close(z->compress_stream);
		z->compress_stream=NULL;
	}else if((r=compressor_stream_prepare(z->decompress_stream,15))){
		compressor_stream_close(z->decompress_stream);
		compressor_stream_close(z->compress_stream);
		z->decompress_stream=NULL;
		z->compress_stream=NULL;
	}else z->decompress_ready=true;
	return r;
}

int zram_create(const char*name,dev_t dev,size_t bytes,zram_device**out){
	zram_device*z;
	int r;
	if(!name||!*name||!out||bytes<PAGE_SIZE||bytes%PAGE_SIZE)return EINVAL;
	*out=NULL;
	if(!(z=zalloc(sizeof(*z))))return ENOMEM;
	z->pages=bytes/PAGE_SIZE;
	z->pool_size=bytes;
	if(z->pages>SIZE_MAX/sizeof(*z->slots)){
		r=EOVERFLOW;
		goto fail;
	}
	z->slots=calloc(z->pages,sizeof(*z->slots));
	z->pool=zalloc(bytes);
	z->compress_buffer=malloc(PAGE_SIZE);
	z->read_buffer=malloc(PAGE_SIZE);
	if(!z->slots||!z->pool||!z->compress_buffer||!z->read_buffer){
		r=ENOMEM;
		goto fail;
	}
	if((r=zram_streams_init(z)))goto fail;
	z->resident_bytes=sizeof(*z)+z->pages*sizeof(*z->slots)+
		bytes+2U*PAGE_SIZE+
		compressor_stream_memory(z->compress_stream)+
		compressor_stream_memory(z->decompress_stream);
	z->mem_limit=z->resident_bytes;
	spinlock_init(&z->lock);
	blk_queue_init(&z->queue);
	strlcpy(z->disk.name,name,sizeof(z->disk.name));
	z->disk.dev=dev;
	z->disk.capacity=bytes/BLOCK_SECTOR_SIZE;
	z->disk.logical_block_size=PAGE_SIZE;
	z->disk.physical_block_size=PAGE_SIZE;
	z->disk.no_partition_scan=true;
	z->disk.queue=&z->queue;
	z->disk.ops=&zram_ops;
	z->disk.private=z;
	z->stats.mem_used_total=z->resident_bytes;
	z->stats.mem_used_max=z->resident_bytes;
	z->stats.mem_limit=z->mem_limit;
	if((r=add_disk(&z->disk)))goto fail;
	*out=z;
	return 0;
fail:
	if(z->decompress_stream)compressor_stream_close(z->decompress_stream);
	if(z->compress_stream)compressor_stream_close(z->compress_stream);
	free(z->read_buffer),free(z->compress_buffer),free(z->pool),free(z->slots),free(z);
	return r;
}

int zram_destroy(zram_device*z){
	int r;
	if(!z)return EINVAL;
	if((r=del_disk(&z->disk)))return r;
	if(z->decompress_stream)compressor_stream_close(z->decompress_stream);
	if(z->compress_stream)compressor_stream_close(z->compress_stream);
	free(z->read_buffer),free(z->compress_buffer),free(z->pool),free(z->slots),free(z);
	return 0;
}

int zram_reset(zram_device*z){
	if(!z)return EINVAL;
	spinlock_lock(&z->lock);
	for(size_t i=0;i<z->pages;i++)memzero(&z->slots[i],sizeof(z->slots[i]));
	z->used_pages=0;
	memzero(&z->stats,sizeof(z->stats));
	z->stats.mem_used_total=z->resident_bytes;
	z->stats.mem_used_max=z->resident_bytes;
	z->stats.mem_limit=z->mem_limit;
	spinlock_unlock(&z->lock);
	return 0;
}

int zram_set_mem_limit(zram_device*z,size_t bytes){
	if(!z)return EINVAL;
	if(!bytes)bytes=z->resident_bytes;
	if(bytes>z->resident_bytes)return EINVAL;
	spinlock_lock(&z->lock);
	if(bytes<z->resident_bytes){
		spinlock_unlock(&z->lock);
		return EBUSY;
	}
	z->mem_limit=bytes;
	z->stats.mem_limit=bytes;
	spinlock_unlock(&z->lock);
	return 0;
}

size_t zram_disksize(const zram_device*z){
	return z?z->pages*PAGE_SIZE:0;
}

size_t zram_pages(const zram_device*z){
	return z?z->pages:0;
}

int zram_get_stats(const zram_device*z,zram_stats*out){
	zram_device*device=(zram_device*)z;
	if(!device||!out)return EINVAL;
	spinlock_lock(&device->lock);
	*out=device->stats;
	spinlock_unlock(&device->lock);
	return 0;
}

bool zram_decompress_ready(const zram_device*z){
	return z&&z->decompress_ready;
}

size_t zram_decompress_allocations(const zram_device*z){
	return z&&z->decompress_stream?
		compressor_stream_allocations(z->decompress_stream):0;
}

int zram_store_page(zram_device*z,size_t index,const void*data){
	int r;
	if(!z||!data)return EINVAL;
	spinlock_lock(&z->lock);
	r=zram_store_locked(z,index,data);
	if(r)z->stats.failed_writes++;
	spinlock_unlock(&z->lock);
	return r;
}

int zram_read_page(zram_device*z,size_t index,void*data){
	int r;
	if(!z||!data)return EINVAL;
	spinlock_lock(&z->lock);
	r=zram_read_locked(z,index,data);
	if(r)z->stats.failed_reads++;
	spinlock_unlock(&z->lock);
	return r;
}

int zram_clone_page(zram_device*z,size_t from,size_t to){
	zram_slot*src,*dst;
	int r=0;
	if(!z)return EINVAL;
	spinlock_lock(&z->lock);
	if(from>=z->pages||to>=z->pages)r=EINVAL;
	else if(from!=to){
		src=&z->slots[from],dst=&z->slots[to];
		if(!(src->flags&ZRAM_SLOT_USED))zram_slot_drop_locked(z,dst);
		else if(z->mem_limit<z->resident_bytes)r=ENOSPC;
		else{
			size_t offset=0;
			if(src->size&&(r=zram_pool_alloc_locked(z,to,src->size,
				&offset)))goto out;
			if(src->size)memmove(z->pool+offset,z->pool+src->offset,
				src->size);
			zram_slot_drop_locked(z,dst);
			*dst=*src;
			dst->offset=offset;
			if(src->flags&ZRAM_SLOT_USED){
				z->used_pages++;
				z->stats.orig_data_size+=PAGE_SIZE;
				z->stats.compr_data_size+=src->size;
				z->stats.pages_stored++;
				if(src->flags&ZRAM_SLOT_SAME)z->stats.same_pages++;
				if(src->flags&ZRAM_SLOT_HUGE)z->stats.huge_pages++;
			}
		}
	}
out:
	spinlock_unlock(&z->lock);
	return r;
}

bool zram_discard_page(zram_device*z,size_t index){
	bool had;
	if(!z)return false;
	spinlock_lock(&z->lock);
	had=index<z->pages&&(z->slots[index].flags&ZRAM_SLOT_USED);
	if(had)zram_slot_drop_locked(z,&z->slots[index]),z->stats.notify_free++;
	spinlock_unlock(&z->lock);
	return had;
}
