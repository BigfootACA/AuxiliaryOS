/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The image cache. Each entry is one decoded and scaled image held in its own
 * System V shared memory segment; the key is what was asked for (icon or
 * file, name, size) and the stamp of the source when it was decoded. The
 * least recently used entries leave first, when either the entry count or
 * the byte budget would be exceeded.
 */

#include"imaged.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/shm.h>
#include<sys/stat.h>

int imaged_publish(const gui_image*image,struct imaged_reply*reply){
	size_t bytes;
	void*target;
	int id,saved;
	if(!image||!image->pixels||!image->width||!image->height||!reply){errno=EINVAL;return -1;}
	bytes=image->stride*image->height;
	if((id=shmget(IPC_PRIVATE,bytes,IPC_CREAT|0644))<0)return -1;
	if((target=shmat(id,NULL,0))==(void*)-1){
		saved=errno;
		(void)shmctl(id,IPC_RMID,NULL);
		errno=saved;
		return -1;
	}
	memcpy(target,image->pixels,bytes);
	(void)shmdt(target);
	*reply=(struct imaged_reply){
		.version=IMAGED_PROTOCOL_VERSION,
		.error=0,
		.segment=id,
		.format=IMAGED_FORMAT_ARGB8888,
		.width=image->width,
		.height=image->height,
		.stride=(uint32_t)image->stride,
		.bytes=bytes,
	};
	return 0;
}

void imaged_withdraw(int32_t segment){
	if(segment>=0)(void)shmctl(segment,IPC_RMID,NULL);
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

static int imaged_default_decode(void*opaque,const struct imaged_request*request,gui_image*image){
	char path[IMAGED_NAME_MAX+64U];
	(void)opaque;
	if(imaged_source_path(request,path,sizeof(path))<0)return -1;
	return gui_image_load(path,request->size,image);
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
	imaged_withdraw(entry->reply.segment);
	cache->bytes-=entry->reply.bytes;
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

static int imaged_fail(imaged_cache*cache,struct imaged_reply*reply,int error){
	*reply=(struct imaged_reply){.version=IMAGED_PROTOCOL_VERSION,.error=error?:EIO,.segment=-1};
	cache->stats.failures++;
	errno=error?:EIO;
	return -1;
}

int imaged_cache_lookup(imaged_cache*cache,const struct imaged_request*request,struct imaged_reply*reply){
	imaged_stamp stamp={0};
	struct imaged_reply published;
	imaged_entry*entry;
	gui_image image;
	if(!cache||!request||!reply){errno=EINVAL;return -1;}
	if(request->version!=IMAGED_PROTOCOL_VERSION)return imaged_fail(cache,reply,EPROTO);
	if(request->type!=IMAGED_REQUEST_ICON&&request->type!=IMAGED_REQUEST_FILE)return imaged_fail(cache,reply,EINVAL);
	if(!memchr(request->name,'\0',sizeof(request->name))||!request->name[0])return imaged_fail(cache,reply,EINVAL);
	if(request->size>IMAGED_MAX_SIZE)return imaged_fail(cache,reply,E2BIG);
	if(cache->source.stamp(cache->source.opaque,request,&stamp)<0)return imaged_fail(cache,reply,errno);
	cache->tick++;
	for(size_t index=0;index<cache->count;index++){
		entry=&cache->entries[index];
		if(entry->type!=request->type||entry->size!=request->size||strcmp(entry->name,request->name))continue;
		if(entry->stamp.modified_ns==stamp.modified_ns&&entry->stamp.size==stamp.size){
			entry->used=cache->tick;
			cache->stats.hits++;
			*reply=entry->reply;
			return 0;
		}
		/* The source changed under the cached copy. */
		imaged_cache_remove(cache,index);
		break;
	}
	cache->stats.misses++;
	memset(&image,0,sizeof(image));
	if(cache->source.decode(cache->source.opaque,request,&image)<0)return imaged_fail(cache,reply,errno);
	if((uint64_t)image.stride*image.height>cache->budget){
		gui_image_destroy(&image);
		return imaged_fail(cache,reply,EFBIG);
	}
	imaged_cache_reserve(cache,(uint64_t)image.stride*image.height);
	if(imaged_publish(&image,&published)<0){
		int saved=errno;
		gui_image_destroy(&image);
		return imaged_fail(cache,reply,saved);
	}
	gui_image_destroy(&image);
	entry=&cache->entries[cache->count++];
	memset(entry,0,sizeof(*entry));
	entry->type=request->type;
	entry->size=request->size;
	strlcpy(entry->name,request->name,sizeof(entry->name));
	entry->stamp=stamp;
	entry->reply=published;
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
