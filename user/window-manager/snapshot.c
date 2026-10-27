/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>
#include<ipcbus.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>

/* Pixels go straight into a sealed memfd, which an answer on the bus shares as it is. */
static int wm_snapshot_alloc(wm_snapshot*snapshot,size_t size){
	void*pixels;
	if((snapshot->fd=ipcbus_shm_create("wm-snapshot",size,&pixels))<0)return -1;
	snapshot->pixels=pixels,snapshot->capacity=size;
	return 0;
}

int wm_snapshot_capture(
	wm_state*state,uint32_t id,uint32_t width,uint32_t height,
	wm_snapshot*snapshot
){
	gui_window_snapshot captured;
	size_t size;
	if(!state||!snapshot||!id||id==WINDOW_UAPI_ID_AUTO||!width||!height){
		errno=EINVAL;
		return -1;
	}
	memset(snapshot,0,sizeof(*snapshot));
	snapshot->fd=-1;
	if(width>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||height>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT||
		(uint64_t)width*height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS){
		errno=E2BIG;
		return -1;
	}
	if((size_t)width>SIZE_MAX/4U||(size_t)width*4U>SIZE_MAX/height){
		errno=EOVERFLOW;
		return -1;
	}
	size=(size_t)width*height*4U;
	if(wm_snapshot_alloc(snapshot,size)<0)return -1;
	/* The kernel copies into the memfd the answer shares: no copy of the pixels here. */
	if(gui_window_client_manager_snapshot_shared(
		&state->manager,id,0,width,height,WINDOW_FORMAT_BGRA8888,
		snapshot->fd,size,&captured
	)<0){
		wm_snapshot_release(snapshot);
		return -1;
	}
	snapshot->info=(struct wm_snapshot_info){
		.version=WM_SNAPSHOT_VERSION,
		.size=sizeof(snapshot->info),
		.window_id=id,
		.format=WINDOW_FORMAT_BGRA8888,
		.width=width,
		.height=height,
		.stride=captured.stride,
		.frame=captured.frame,
		.data_size=captured.copied,
	};
	return 0;
}

/*
 * The whole output at its own size. The kernel answers EBUSY while it is
 * composing, and ESTALE when the mode changed after the size was asked, so
 * both start over after a short wait.
 */
int wm_screenshot_capture(wm_state*state,wm_snapshot*snapshot){
	gui_window_capture captured;
	unsigned spins=0;
	size_t size;
	if(!state||!snapshot){errno=EINVAL;return -1;}
	memset(snapshot,0,sizeof(*snapshot));
	snapshot->fd=-1;
	for(;;){
		if(gui_window_client_manager_capture(
			&state->manager,WINDOW_FORMAT_BGRA8888,NULL,0,&captured
		)<0)return -1;
		size=(size_t)captured.stride*captured.height;
		if(wm_snapshot_alloc(snapshot,size)<0)return -1;
		if(gui_window_client_manager_capture_shared(
			&state->manager,WINDOW_FORMAT_BGRA8888,snapshot->fd,size,&captured
		)==0)break;
		wm_snapshot_release(snapshot);
		if((errno!=EBUSY&&errno!=ESTALE)||spins>=40U)return -1;
		wm_sleep_ms(1);
		spins++;
	}
	snapshot->info=(struct wm_snapshot_info){
		.version=WM_SNAPSHOT_VERSION,
		.size=sizeof(snapshot->info),
		.format=WINDOW_FORMAT_BGRA8888,
		.width=captured.width,
		.height=captured.height,
		.stride=captured.stride,
		.data_size=captured.copied,
	};
	return 0;
}

void wm_snapshot_release(wm_snapshot*snapshot){
	if(!snapshot)return;
	if(snapshot->pixels)(void)munmap(snapshot->pixels,snapshot->capacity);
	if(snapshot->fd>=0)(void)close(snapshot->fd);
	memset(snapshot,0,sizeof(*snapshot));
	snapshot->fd=-1;
}
