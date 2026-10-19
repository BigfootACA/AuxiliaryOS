/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/icon-client.h>
#include<gui/image-client.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/shm.h>
#include<unistd.h>

/*
 * A client's view of the session's shared icons. imaged's segment is attached
 * read-only, or, without imaged, the window manager's pool is mapped; either
 * way every process that shows the same icon reads the same pages, so an
 * application pays one mapping and no decoding for an icon it draws.
 */

#define GUI_ICON_CLIENT_ENTRIES 16U

typedef struct gui_icon_client_slot{
	char name[WM_ICON_NAME_MAX];
	uint32_t size;
	gui_icon_view view;
	size_t bytes;
	bool resolved;
	bool shared_segment;
}gui_icon_client_slot;

static gui_icon_client_slot gui_icon_client_slots[GUI_ICON_CLIENT_ENTRIES];
static size_t gui_icon_client_count;

int gui_icon_client_get(
	const char*socket_path,const char*name,uint32_t size,gui_icon_view*view
){
	struct wm_icon_info info;
	gui_icon_client_slot*slot;
	gui_image_view shared;
	void*pixels;
	int fd=-1;
	if(!name||!name[0]||!view||strlen(name)>=WM_ICON_NAME_MAX){
		errno=EINVAL;
		return -1;
	}
	if(!size)size=24U;
	for(size_t index=0;index<gui_icon_client_count;index++){
		slot=&gui_icon_client_slots[index];
		if(slot->size!=size||strcmp(slot->name,name))continue;
		if(!slot->resolved){errno=ENOENT;return -1;}
		*view=slot->view;
		return 0;
	}
	if(gui_icon_client_count>=GUI_ICON_CLIENT_ENTRIES){errno=ENOSPC;return -1;}
	slot=&gui_icon_client_slots[gui_icon_client_count++];
	memset(slot,0,sizeof(*slot));
	strlcpy(slot->name,name,sizeof(slot->name));
	slot->size=size;
	if(gui_image_client_attach(NULL,IMAGED_REQUEST_ICON,name,size,&shared)==0){
		slot->bytes=shared.bytes;
		slot->view=(gui_icon_view){
			.width=shared.width,
			.height=shared.height,
			.stride=shared.stride,
			.pixels=shared.pixels,
		};
		slot->shared_segment=true;
		slot->resolved=true;
		*view=slot->view;
		return 0;
	}
	/* A failure is remembered too, so a missing icon is asked for only once. */
	if(gui_wm_client_icon(socket_path,name,size,&info,&fd)<0)return -1;
	pixels=mmap(NULL,(size_t)info.bytes,PROT_READ,MAP_SHARED,fd,0);
	(void)close(fd);
	if(pixels==MAP_FAILED)return -1;
	slot->bytes=(size_t)info.bytes;
	slot->view=(gui_icon_view){
		.width=info.width,
		.height=info.height,
		.stride=(size_t)info.stride,
		.pixels=pixels,
	};
	slot->resolved=true;
	*view=slot->view;
	return 0;
}

void gui_icon_client_release(void){
	for(size_t index=0;index<gui_icon_client_count;index++){
		gui_icon_client_slot*slot=&gui_icon_client_slots[index];
		if(slot->resolved&&slot->view.pixels&&slot->shared_segment)
			(void)shmdt(slot->view.pixels);
		else if(slot->resolved&&slot->view.pixels)
			(void)munmap((void*)slot->view.pixels,slot->bytes);
		memset(slot,0,sizeof(*slot));
	}
	gui_icon_client_count=0;
}
