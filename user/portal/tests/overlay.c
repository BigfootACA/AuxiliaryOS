/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/window-client.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

int main(void){
	gui_window_client client;
	gui_window_caps caps;
	uint32_t id;
	gui_window_client_init(&client);
	if(gui_window_client_open(&client,0)<0||gui_window_client_get_caps(&client,&caps)<0)return 1;
	gui_window_create_options options={.width=caps.width,.height=caps.height,
		.format=caps.preferred_format,.opacity=255,.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.flags=WINDOW_CREATE_VISIBLE|WINDOW_CREATE_NO_INPUT|WINDOW_CREATE_NO_KEYBOARD_FOCUS};
	if(gui_window_client_create(&client,&options,&id)<0||gui_window_client_map(&client)<0)return 2;
	if(gui_window_client_manager_set_cursor(&client,id,true,0)>=0||
		(errno!=EACCES&&errno!=EPERM))return 3;
	memset(gui_window_client_pixels(&client),255,gui_window_client_mapping_size(&client));
	if(gui_window_client_present(&client,true,0,NULL)<0)return 4;
	for(unsigned i=0;i<300;i++){
		if(gui_window_client_restack(&client,WINDOW_RESTACK_RAISE,0)<0)return 5;
		if(i==2){printf("overlay %u ready\n",id);fflush(stdout);}
		usleep(100000);
	}
	(void)gui_window_client_close(&client);
	return 0;
}
