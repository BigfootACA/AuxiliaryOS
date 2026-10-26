/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The image cache. Each entry is one decoded and scaled image held in its own
 * sealed memfd; the key is what was asked for (icon or file, name, size) and
 * the stamp of the source when it was decoded. The least recently used
 * entries leave first, when either the entry count or the byte budget would
 * be exceeded.
 */

#include"imaged.h"
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<sys/stat.h>

static int imaged_animation_check(const gui_image_animation*image,size_t*frame_bytes){
	uint64_t frame_size,duration=0;
	if(!image->width||!image->height||!image->stride||!image->pixels||
		!image->frame_count||image->frame_count>IMAGED_MAX_FRAMES||!image->frames||
		image->loop_count>IMAGE_LOOP_LIMIT||image->duration_ms>IMAGE_DURATION_LIMIT)return EINVAL;
	int error=imaged_layout_check(
		image->width,image->height,image->stride,image->frame_count,
		image->size,&frame_size
	);
	if(error)return error;
	*frame_bytes=(size_t)frame_size;
	for(uint32_t index=0;index<image->frame_count;index++){
		const image_frame*frame=&image->frames[index];
		if(frame->offset!=*frame_bytes*index||
			frame->delay_ms>IMAGE_FRAME_DELAY_LIMIT||
			(image->frame_count>1&&frame->delay_ms<IMAGE_FRAME_DELAY_MIN))return EINVAL;
		duration+=frame->delay_ms;
		if(duration>IMAGE_DURATION_LIMIT)return EFBIG;
	}
	return duration==image->duration_ms?0:EINVAL;
}

int imaged_publish(const gui_image_animation*image,imaged_image*published){
	image_frame*frames;
	size_t bytes;
	void*target;
	int fd;
	if(!image||!published){errno=EINVAL;return -1;}
	int error=imaged_animation_check(image,&bytes);
	if(error){errno=error;return -1;}
	if(!(frames=malloc(image->frame_count*sizeof(*frames)))){errno=ENOMEM;return -1;}
	memcpy(frames,image->frames,image->frame_count*sizeof(*frames));
	bytes=image->size;
	if((fd=ipcbus_shm_create("imaged",bytes,&target))<0){
		free(frames);
		return -1;
	}
	memcpy(target,image->pixels,bytes);
	(void)munmap(target,bytes);
	*published=(imaged_image){
		.fd=fd,
		.width=image->width,
		.height=image->height,
		.stride=(uint32_t)image->stride,
		.bytes=bytes,
		.frame_count=image->frame_count,
		.loop_count=image->loop_count,
		.duration_ms=image->duration_ms,
		.frames=frames,
	};
	return 0;
}

void imaged_withdraw(imaged_image*image){
	if(!image)return;
	if(image->fd>=0)(void)close(image->fd);
	free(image->frames);
	memset(image,0,sizeof(*image));
	image->fd=-1;
}

/* Theme icons and absolute file paths resolve to one file on disk. */
static int imaged_source_path(const struct imaged_request*request,char*path,size_t length){
	if(request->type==IMAGED_REQUEST_ICON)return gui_icon_path(request->name,path,length);
	if(request->name[0]!='/'){errno=EINVAL;return -1;}
	if(strlen(request->name)>=length){errno=ENAMETOOLONG;return -1;}
	strlcpy(path,request->name,length);
	return 0;
}

static int imaged_default_stamp(void*opaque,const struct imaged_request*request,imaged_stamp*stamp){
	char path[IMAGED_NAME_MAX+64U];
	struct stat info;
	(void)opaque;
	if(imaged_source_path(request,path,sizeof(path))<0)return -1;
	if(stat(path,&info)<0)return -1;
	if(!S_ISREG(info.st_mode)){errno=EINVAL;return -1;}
	stamp->modified_ns=(uint64_t)info.st_mtime*1000000000U+info.st_mtime_nsec;
	stamp->size=(uint64_t)info.st_size;
	return 0;
}

static int imaged_default_decode(void*opaque,const struct imaged_request*request,gui_image_animation*image){
	char path[IMAGED_NAME_MAX+64U];
	(void)opaque;
	if(imaged_source_path(request,path,sizeof(path))<0)return -1;
	return gui_image_animation_load(path,request->size,request->animate,image);
}

const imaged_source imaged_default_source={
	.stamp=imaged_default_stamp,
	.decode=imaged_default_decode,
	.opaque=NULL,
};

int imaged_cache_init(imaged_cache*cache,size_t capacity,uint64_t budget,const imaged_source*source){
	if(!cache||!capacity||!budget||!source||!source->stamp||!source->decode){errno=EINVAL;return -1;}
	memset(cache,0,sizeof(*cache));
	if(!(cache->entries=calloc(capacity,sizeof(*cache->entries))))return -1;
	cache->capacity=capacity;
	cache->budget=budget;
	cache->source=*source;
	return 0;
}

static void imaged_cache_remove(imaged_cache*cache,size_t index){
	imaged_entry*entry=&cache->entries[index];
	cache->bytes-=entry->image.bytes;
	imaged_withdraw(&entry->image);
	cache->entries[index]=cache->entries[--cache->count];
}

void imaged_cache_destroy(imaged_cache*cache){
	if(!cache)return;
	while(cache->count)imaged_cache_remove(cache,cache->count-1U);
	free(cache->entries);
	memset(cache,0,sizeof(*cache));
}

/* Make room for bytes more, oldest first. */
static void imaged_cache_reserve(imaged_cache*cache,uint64_t bytes){
	while(cache->count&&(cache->count>=cache->capacity||cache->bytes+bytes>cache->budget)){
		size_t oldest=0;
		for(size_t index=1;index<cache->count;index++)
			if(cache->entries[index].used<cache->entries[oldest].used)oldest=index;
		imaged_cache_remove(cache,oldest);
		cache->stats.evictions++;
	}
}

static int imaged_fail(imaged_cache*cache,imaged_image*image,int error){
	*image=(imaged_image){.fd=-1};
	cache->stats.failures++;
	errno=error?:EIO;
	return -1;
}

int imaged_cache_lookup(imaged_cache*cache,const struct imaged_request*request,imaged_image*reply){
	imaged_stamp stamp={0};
	imaged_image published;
	imaged_entry*entry;
	gui_image_animation image;
	if(!cache||!request||!reply){errno=EINVAL;return -1;}
	if(request->type!=IMAGED_REQUEST_ICON&&request->type!=IMAGED_REQUEST_FILE)return imaged_fail(cache,reply,EINVAL);
	if(!memchr(request->name,'\0',sizeof(request->name))||!request->name[0])return imaged_fail(cache,reply,EINVAL);
	if(request->size>IMAGED_MAX_SIZE)return imaged_fail(cache,reply,E2BIG);
	if(cache->source.stamp(cache->source.opaque,request,&stamp)<0)return imaged_fail(cache,reply,errno);
	cache->tick++;
	for(size_t index=0;index<cache->count;index++){
		entry=&cache->entries[index];
		if(entry->type!=request->type||entry->size!=request->size||
			entry->animate!=request->animate||strcmp(entry->name,request->name))continue;
		if(entry->stamp.modified_ns==stamp.modified_ns&&entry->stamp.size==stamp.size){
			entry->used=cache->tick;
			cache->stats.hits++;
			*reply=entry->image;
			return 0;
		}
		/* The source changed under the cached copy. */
		imaged_cache_remove(cache,index);
		break;
	}
	cache->stats.misses++;
	memset(&image,0,sizeof(image));
	if(cache->source.decode(cache->source.opaque,request,&image)<0)return imaged_fail(cache,reply,errno);
	if(image.size>cache->budget){
		gui_image_animation_destroy(&image);
		return imaged_fail(cache,reply,EFBIG);
	}
	imaged_cache_reserve(cache,image.size);
	if(imaged_publish(&image,&published)<0){
		int saved=errno;
		gui_image_animation_destroy(&image);
		return imaged_fail(cache,reply,saved);
	}
	gui_image_animation_destroy(&image);
	entry=&cache->entries[cache->count++];
	memset(entry,0,sizeof(*entry));
	entry->type=request->type;
	entry->size=request->size;
	entry->animate=request->animate;
	strlcpy(entry->name,request->name,sizeof(entry->name));
	entry->stamp=stamp;
	entry->image=published;
	entry->used=cache->tick;
	cache->bytes+=published.bytes;
	*reply=published;
	return 0;
}

void imaged_cache_stats(const imaged_cache*cache,struct imaged_stats*stats){
	if(!cache||!stats)return;
	*stats=cache->stats;
	stats->entries=cache->count;
	stats->bytes=cache->bytes;
	stats->budget=cache->budget;
}
