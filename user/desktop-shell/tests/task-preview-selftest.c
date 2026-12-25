/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../task-preview.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

typedef struct preview_mock{
	unsigned calls;
	unsigned releases;
	const void*last_released;
	uint64_t frame;
	uint8_t value;
	int error;
}preview_mock;

static unsigned failures;

static void preview_release(void*opaque,const void*pixels){
	preview_mock*mock=opaque;
	mock->releases++;
	mock->last_released=pixels;
}

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int preview_fetch(
	void*opaque,uint32_t id,uint64_t birth,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
){
	preview_mock*mock=opaque;
	(void)birth;
	size_t size=(size_t)width*height*4U;
	mock->calls++;
	if(mock->error){errno=mock->error;return -1;}
	/* As the manager does. */
	if(width>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||height>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT||
		(uint64_t)width*height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS){errno=E2BIG;return -1;}
	if(capacity<size){errno=ENOSPC;return -1;}
	memset(pixels,mock->value,size);
	*result=(struct wm_snapshot_info){
		.version=WM_SNAPSHOT_VERSION,
		.size=sizeof(*result),
		.window_id=id,
		.format=WINDOW_FORMAT_BGRA8888,
		.width=width,
		.height=height,
		.stride=width*4U,
		.frame=mock->frame,
		.data_size=size,
	};
	return 0;
}

int main(void){
	desktop_shell_task_preview_cache cache;
	desktop_shell_task_preview*preview,*stale;
	preview_mock mock={.frame=5,.value=0x11};
	struct wm_window_info tasks[]={
		{.id=7},
		{.id=8},
		{.id=9},
	};
	struct wm_window_info wide={.id=7,.width=1920,.height=1080,.birth=5,.revision=5};
	struct wm_window_info portrait={.id=8,.width=1080,.height=1920,.birth=8,.revision=1};
	uint32_t width=0,height=0;
	desktop_shell_task_preview_cache_init(&cache);
	desktop_shell_task_preview_cache_set_release(&cache,preview_release,&mock);
	check(desktop_shell_task_preview_size(1920,1080,256,144,&width,&height)==0&&
		width==256&&height==144,"wide previews fill matching bounded geometry");
	check(desktop_shell_task_preview_size(1080,1920,256,144,&width,&height)==0&&
		width==81&&height==144,"portrait previews preserve aspect ratio inside the viewport");
	check(desktop_shell_task_preview_size(1920,1080,1024,1024,&width,&height)==0&&
		width==1024&&height==576,"a card larger than any capture still gets its fitted size");
	check(desktop_shell_task_active_index(tasks,3,8)==1,
		"task switcher preserves the previously active hidden application");
	tasks[2].flags=WINDOW_STATE_FOCUSED;
	check(desktop_shell_task_active_index(tasks,3,8)==2,
		"task switcher prefers the currently focused application");
	check(desktop_shell_task_active_index(tasks,3,42)==2,
		"task switcher retains focused selection when the previous task closed");
	tasks[2].flags=0;
	check(desktop_shell_task_active_index(tasks,3,42)==0&&
		desktop_shell_task_active_index(NULL,0,8)==(size_t)-1,
		"task switcher uses the first task fallback and handles an empty list");
	tasks[0].flags=WINDOW_STATE_VISIBLE;
	tasks[1].flags=WINDOW_STATE_FOCUSED;
	check(desktop_shell_taskbar_active_index(tasks,3,7)==0,
		"taskbar ignores stale focus on a hidden task and keeps a visible previous task");
	tasks[0].flags=0;
	check(desktop_shell_taskbar_active_index(tasks,3,7)==(size_t)-1,
		"taskbar clears selection after its previously active task is hidden");
	tasks[2].flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED;
	check(desktop_shell_taskbar_active_index(tasks,3,7)==2&&
		desktop_shell_taskbar_active_index(NULL,0,7)==(size_t)-1,
		"taskbar selects a visible focused task and handles an empty list");
	desktop_shell_task_preview_cache_begin(&cache);
	preview=desktop_shell_task_preview_cache_get(&cache,&wide,256,144,preview_fetch,&mock);
	desktop_shell_task_preview_cache_finish(&cache);
	check(preview&&cache.count==1&&mock.calls==1&&mock.releases==0&&preview->width==256&&
		preview->height==144&&preview->frame==5&&preview->pixels[0]==0x11,
		"preview cache captures a first frame with bounded storage");
	desktop_shell_task_preview_cache_begin(&cache);
	check(desktop_shell_task_preview_cache_get(
		&cache,&wide,256,144,preview_fetch,&mock
	)==preview&&mock.calls==1&&mock.releases==0,"matching window frames reuse cached pixels");
	desktop_shell_task_preview_cache_finish(&cache);
	wide.revision=6;
	mock.frame=6;
	mock.value=0x22;
	desktop_shell_task_preview_cache_begin(&cache);
	preview=desktop_shell_task_preview_cache_get(&cache,&wide,256,144,preview_fetch,&mock);
	desktop_shell_task_preview_cache_finish(&cache);
	check(preview&&mock.calls==2&&mock.releases==1&&preview->frame==6&&preview->pixels[0]==0x22,
		"changed window frames replace cached pixels");
	stale=preview;
	wide.revision=7;
	mock.error=EBUSY;
	desktop_shell_task_preview_cache_begin(&cache);
	preview=desktop_shell_task_preview_cache_get(&cache,&wide,256,144,preview_fetch,&mock);
	desktop_shell_task_preview_cache_finish(&cache);
	check(preview==stale&&mock.calls==3&&mock.releases==1&&preview->frame==6&&preview->pixels[0]==0x22,
		"busy surfaces keep their last complete preview");
	wide.birth++;
	check(!desktop_shell_task_preview_cache_get(&cache,&wide,256,144,preview_fetch,&mock),
		"a reused id cannot receive an earlier surface's preview");
	mock.error=0;
	mock.frame=1;
	mock.value=0x33;
	desktop_shell_task_preview_cache_begin(&cache);
	preview=desktop_shell_task_preview_cache_get(&cache,&portrait,256,144,preview_fetch,&mock);
	desktop_shell_task_preview_cache_finish(&cache);
	check(preview&&cache.count==1&&mock.releases==2&&preview->id==8&&preview->width==81&&
		preview->height==144,"cache pruning removes previews for closed windows");
	desktop_shell_task_preview_cache_begin(&cache);
	preview = desktop_shell_task_preview_cache_get(&cache, &portrait,
						       2000, 2400,
						       preview_fetch, &mock);
	desktop_shell_task_preview_cache_finish(&cache);
	check(preview && preview->width == 900 &&
	      preview->height == WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT,
	      "a card larger than the manager's limit captures at that limit");
	/* Each side within its limit is not enough: a tablet's card has too many pixels in all. */
	portrait.width=1904,portrait.height=2900,portrait.revision++;
	desktop_shell_task_preview_cache_begin(&cache);
	preview=desktop_shell_task_preview_cache_get(&cache,&portrait,1523,1740,preview_fetch,&mock);
	desktop_shell_task_preview_cache_finish(&cache);
	check(preview&&(uint64_t)preview->width*preview->height<=WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS&&
		(uint64_t)preview->width*preview->height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS*9U/10U,
		"a card within both sides' limits captures no more pixels than the manager takes");
	check(!desktop_shell_task_preview_failed(&cache,EBUSY)&&desktop_shell_task_preview_failed(&cache,E2BIG)&&
		!desktop_shell_task_preview_failed(&cache,E2BIG)&&desktop_shell_task_preview_failed(&cache,ENOENT),
		"a preview that keeps failing is told once, and a busy window not at all");
	desktop_shell_task_preview_cache_destroy(&cache);
	check(!cache.entries&&!cache.count&&mock.releases==5,
		"preview cache destruction releases all entries");
	if(failures){
		printf("task preview selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("task preview selftest: all checks passed");
	return 0;
}
