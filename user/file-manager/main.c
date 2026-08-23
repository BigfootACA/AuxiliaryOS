/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/file-manager.h>
#include<gui/window-client.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<unistd.h>

static gui_pixel_format file_manager_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int file_manager_canvas_init(
	gui_window_client*client,gui_canvas*canvas
){
	struct window_ioctl_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(client,&info)<0)return -1;
	format=file_manager_canvas_format(info.format);
	if((int)format<0){errno=ENOTSUP;return -1;}
	if(info.width>INT32_MAX||info.height>INT32_MAX||info.stride>SIZE_MAX||
		info.buffer_size>SIZE_MAX){errno=EOVERFLOW;return -1;}
	return gui_canvas_init(
		canvas,gui_window_client_pixels(client),(size_t)info.buffer_size,
		info.width,info.height,(size_t)info.stride,format
	);
}

static int file_manager_present(
	gui_window_client*client,gui_canvas*canvas
){
	gui_rect damage;
	if(gui_canvas_take_damage(canvas,&damage)){
		if(gui_window_client_damage(client,&damage,0)<0)return -1;
		return gui_window_client_present(client,false,0,NULL);
	}
	return 0;
}

static int file_manager_draw(
	gui_file_manager*manager,gui_window_client*client,gui_canvas*canvas,
	const gui_theme*theme
){
	gui_rect frame={0,0,canvas->width,canvas->height};
	if(gui_file_manager_render(
		manager,canvas,&frame,gui_font_builtin(),theme
	)<0)return -1;
	return file_manager_present(client,canvas);
}

static void file_manager_usage(const char*name){
	printf(
		"Usage: %s [DIRECTORY]\n"
		"Open a graphical file manager window.\n",name);
}

int main(int argc,char**argv){
	gui_window_client client;
	gui_file_manager*manager=NULL;
	gui_canvas canvas;
	gui_theme theme;
	gui_window_create_options options;
	char*cwd=NULL;
	const char*path;
	uint32_t format;
	int result=1;
	if(argc>2){file_manager_usage(argv[0]);return 2;}
	if(argc==2&&!strcmp(argv[1],"--help")){file_manager_usage(argv[0]);return 0;}
	if(argc==1){
		if(!(cwd=malloc(GUI_FILE_MANAGER_PATH_MAX))){perror("file-manager");return 1;}
		path=getcwd(cwd,GUI_FILE_MANAGER_PATH_MAX);
	}else path=argv[1];
	if(!path){perror("file-manager: getcwd");free(cwd);return 1;}
	gui_theme_default(&theme);
	gui_window_client_init(&client);
	if(gui_window_client_open(&client,0,true)<0){
		perror("file-manager: open window");
		free(cwd);
		return 1;
	}
	if((client.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT)){
		fprintf(stderr,"file-manager: window input is not supported\n");
		goto out_close;
	}
	format=client.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(client.caps.supported_formats&WINDOW_FORMAT_BIT(format))){
		fprintf(stderr,"file-manager: no supported pixel format\n");
		goto out_close;
	}
	if(gui_window_client_set_title(&client,"Files")<0){
		perror("file-manager: set window title");
		goto out_close;
	}
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=client.caps.width>960?960:client.caps.width,
		.height=client.caps.height>640?640:client.caps.height,
		.format=format,
		.opacity=UINT8_MAX,
	};
	if(!options.width||!options.height||gui_window_client_create(
		&client,&options,NULL
	)<0||gui_window_client_map(&client)<0||file_manager_canvas_init(&client,&canvas)<0){
		perror("file-manager: create window");
		goto out_destroy;
	}
	if(!(manager=calloc(1,sizeof(*manager)))||gui_file_manager_init(
		manager,gui_file_manager_posix_backend(),NULL
	)<0||gui_file_manager_open_directory(manager,path,true)<0){
		perror("file-manager: open directory");
		goto out_manager;
	}
	free(cwd),cwd=NULL;
	if(file_manager_draw(manager,&client,&canvas,&theme)<0){
		perror("file-manager: draw");
		goto out_manager;
	}
	for(;;){
		struct window_event event;
		int event_result=gui_window_client_wait_event(&client,&event,1000);
		if(event_result<0){
			if(errno==EINTR)continue;
			break;
		}
		if(!event_result)continue;
		if(event.type==WINDOW_EVENT_DESTROYED)break;
		if(event.type==WINDOW_EVENT_CONFIGURE){
			if(gui_window_client_remap(&client)<0||
				file_manager_canvas_init(&client,&canvas)<0||
				file_manager_draw(manager,&client,&canvas,&theme)<0)break;
			continue;
		}
		{
			int handled=gui_file_manager_handle_window_event(
				manager,&event,canvas.width,canvas.height
			);
			if(handled<0&&errno==EPROTO)break;
			if(handled!=0&&file_manager_draw(
				manager,&client,&canvas,&theme
			)<0)break;
		}
	}
	result=0;
out_manager:
	if(manager){
		(void)gui_file_manager_destroy(manager);
		free(manager);
	}
out_destroy:
	if(client.created)(void)gui_window_client_destroy(&client);
out_close:
	free(cwd);
	(void)gui_window_client_close(&client);
	return result;
}
