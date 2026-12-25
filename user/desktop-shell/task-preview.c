/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"task-preview.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/param.h>

static void desktop_shell_task_preview_free(
	desktop_shell_task_preview_cache*cache,desktop_shell_task_preview*preview
){
	if(!preview)return;
	if(cache&&cache->release&&preview->pixels)
		cache->release(cache->release_opaque,preview->pixels);
	free(preview->pixels);
	free(preview);
}

void desktop_shell_task_preview_cache_init(
	desktop_shell_task_preview_cache*cache
){
	if(cache)memset(cache,0,sizeof(*cache));
}

void desktop_shell_task_preview_cache_set_release(
	desktop_shell_task_preview_cache*cache,
	desktop_shell_task_preview_release release,void*opaque
){
	if(!cache)return;
	cache->release=release;
	cache->release_opaque=opaque;
}

void desktop_shell_task_preview_cache_destroy(
	desktop_shell_task_preview_cache*cache
){
	desktop_shell_task_preview*entry,*next;
	if(!cache)return;
	for(entry=cache->entries;entry;entry=next){
		next=entry->next;
		desktop_shell_task_preview_free(cache,entry);
	}
	memset(cache,0,sizeof(*cache));
}

void desktop_shell_task_preview_cache_begin(
	desktop_shell_task_preview_cache*cache
){
	if(!cache)return;
	for(desktop_shell_task_preview*entry=cache->entries;entry;entry=entry->next)
		entry->seen=false;
}

void desktop_shell_task_preview_cache_finish(
	desktop_shell_task_preview_cache*cache
){
	desktop_shell_task_preview**link;
	if(!cache)return;
	link=&cache->entries;
	while(*link){
		desktop_shell_task_preview*entry=*link;
		if(entry->seen){
			link=&entry->next;
			continue;
		}
		*link=entry->next;
		cache->count--;
		desktop_shell_task_preview_free(cache,entry);
	}
}

int desktop_shell_task_preview_size(
	uint32_t source_width,uint32_t source_height,
	uint32_t maximum_width,uint32_t maximum_height,
	uint32_t*width,uint32_t*height
){
	uint32_t scaled_width,scaled_height;
	if(!source_width||!source_height||!maximum_width||!maximum_height||!width||!height){
		errno=EINVAL;
		return -1;
	}
	if((uint64_t)source_width*maximum_height>=(uint64_t)source_height*maximum_width){
		scaled_width=maximum_width;
		scaled_height=(uint32_t)((uint64_t)source_height*maximum_width/source_width);
		if(!scaled_height)scaled_height=1;
	}else{
		scaled_height=maximum_height;
		scaled_width=(uint32_t)((uint64_t)source_width*maximum_height/source_height);
		if(!scaled_width)scaled_width=1;
	}
	*width=scaled_width;
	*height=scaled_height;
	return 0;
}

size_t desktop_shell_task_active_index(
	const struct wm_window_info*windows,size_t count,uint32_t previous_id
){
	size_t previous=(size_t)-1;
	if(!windows||!count)return (size_t)-1;
	for(size_t index=0;index<count;index++){
		if(windows[index].flags&WINDOW_STATE_FOCUSED)return index;
		if(windows[index].id==previous_id)previous=index;
	}
	return previous<count?previous:0;
}

size_t desktop_shell_taskbar_active_index(
	const struct wm_window_info*windows,size_t count,uint32_t previous_id
){
	size_t previous=(size_t)-1;
	if(!windows||!count)return (size_t)-1;
	for(size_t index=0;index<count;index++){
		if((windows[index].flags&(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))==
			(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))return index;
		if(windows[index].id==previous_id&&
			(windows[index].flags&WINDOW_STATE_VISIBLE))previous=index;
	}
	return previous<count?previous:(size_t)-1;
}

bool desktop_shell_task_preview_failed(
	desktop_shell_task_preview_cache*cache,int error
){
	/* A busy window has one the next time. */
	if(!cache||!error||error==EBUSY||error==cache->failure)return false;
	cache->failure=error;
	return true;
}

static desktop_shell_task_preview*desktop_shell_task_preview_find(
	desktop_shell_task_preview_cache*cache,uint32_t id
){
	for(desktop_shell_task_preview*entry=cache->entries;entry;entry=entry->next)
		if(entry->id==id)return entry;
	return NULL;
}

desktop_shell_task_preview*desktop_shell_task_preview_cache_get(
	desktop_shell_task_preview_cache*cache,const struct wm_window_info*window,
	uint32_t maximum_width,uint32_t maximum_height,
	desktop_shell_task_preview_fetch fetch,void*opaque
){
	desktop_shell_task_preview*entry;
	struct wm_snapshot_info captured;
	uint8_t*pixels;
	uint32_t width,height;
	size_t size;
	int saved;
	if(!cache||!window||!fetch){errno=EINVAL;return NULL;}
	/*
	 * A card on a dense screen can be larger than the manager hands out:
	 * capture at most its limit and let the card scale the picture up.
	 * The limit is on each side and on the pixels in all.
	 */
	maximum_width=MIN(maximum_width,WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH);
	maximum_height=MIN(maximum_height,WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT);
	for(;;){
		if(desktop_shell_task_preview_size(
			window->width,window->height,maximum_width,maximum_height,&width,&height
		)<0)return NULL;
		if((uint64_t)width*height<=WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS)break;
		maximum_width=width-width/32U-1U;
		maximum_height=height-height/32U-1U;
	}
	entry=desktop_shell_task_preview_find(cache,window->id);
	if(entry)entry->seen=true;
	if(entry&&entry->pixels&&entry->birth==window->birth&&
		(window->frame?entry->frame==window->frame:entry->revision==window->revision)&&
		entry->width==width&&entry->height==height)return entry;
	size=(size_t)width*height*4U;
	if(!(pixels=malloc(size)))return NULL;
	memset(&captured,0,sizeof(captured));
	if(fetch(opaque,window->id,window->birth,width,height,pixels,size,&captured)<0){
		saved=errno;
		free(pixels);
		if(saved==EBUSY&&entry&&entry->pixels&&entry->birth==window->birth){
			errno=saved;
			return entry;
		}
		errno=saved;
		return NULL;
	}
	if(captured.version!=WM_SNAPSHOT_VERSION||captured.size!=sizeof(captured)||
		captured.window_id!=window->id||captured.format!=WINDOW_FORMAT_BGRA8888||
		captured.width!=width||captured.height!=height||captured.stride!=width*4U||
		captured.reserved0||captured.data_size!=size||captured.reserved[0]||captured.reserved[1]){
		free(pixels);
		errno=EPROTO;
		return NULL;
	}
	if(!entry){
		if(!(entry=calloc(1,sizeof(*entry)))){
			free(pixels);
			return NULL;
		}
		entry->id=window->id;
		entry->next=cache->entries;
		cache->entries=entry;
		cache->count++;
	}
	if(cache->release&&entry->pixels)
		cache->release(cache->release_opaque,entry->pixels);
	free(entry->pixels);
	entry->pixels=pixels;
	entry->size=size;
	entry->width=width;
	entry->height=height;
	entry->stride=captured.stride;
	entry->frame=window->frame?window->frame:captured.frame;
	entry->birth=window->birth;
	entry->revision=window->revision;
	entry->seen=true;
	return entry;
}
