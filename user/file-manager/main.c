/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<gui/style.h>
#include<gui/i18n.h>
#include<gui/window-client.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<getopt.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/wait.h>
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
	/* Chrome metrics follow the window width, so refresh them on every map. */
	(void)gui_style_update(info.width);
	return gui_canvas_init(
		canvas,gui_window_client_pixels(client),(size_t)info.buffer_size,
		info.width,info.height,(size_t)info.stride,format
	);
}

static int file_manager_present(
	gui_window_client*client,gui_canvas*canvas
){
	gui_rect damage;
	int saved;
	if(!gui_canvas_take_damage(canvas,&damage))return 0;
	if(gui_window_client_damage(client,&damage,0)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	if(gui_window_client_present(client,false,0,NULL)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	return 0;
}

static int file_manager_draw(
	gui_file_manager*manager,gui_window_client*client,gui_canvas*canvas,
	const gui_theme*theme,file_manager_accessibility*accessibility
){
	gui_rect frame={0,0,canvas->width,canvas->height};
	if(gui_file_manager_render(
		manager,canvas,&frame,gui_font_builtin(),theme
	)<0)return -1;
	if(accessibility&&file_manager_accessibility_publish(
		accessibility,manager,client,canvas
	)<0)return -1;
	return file_manager_present(client,canvas);
}

static int file_manager_set_title(gui_window_client*client){
	if(!(client->caps.features&WINDOW_FEATURE_TITLE))return 0;
	return gui_window_client_set_title(client,gui_i18n_tr("Files"));
}

static int file_manager_wm_socket(
	unsigned output,char*path,size_t length
){
	int written=output?snprintf(path,length,"%s.%u",WM_SOCKET_DEFAULT,output):
		snprintf(path,length,"%s",WM_SOCKET_DEFAULT);
	if(written<0||(size_t)written>=length){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static void file_manager_sync_ime(
	const gui_file_manager*manager,const gui_window_client*client,
	const char*socket_path,bool*visible
){
	bool requested=manager&&manager->prompt.visible;
	if(!client||!visible||requested==*visible)return;
	if(requested)(void)gui_wm_client_ime_show(socket_path,client->info.id);
	else (void)gui_wm_client_ime_hide(socket_path);
	*visible=requested;
}

static void file_manager_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [DIRECTORY]\n"
		"Open a graphical file manager window.\n\n"
		"  -d, --display=INDEX  use /dev/windowINDEX (default: 0)\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int file_manager_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int file_manager_parse_options(
	int argc,char**argv,unsigned*output,const char**path
){
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(file_manager_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,output)<0)return -1;
		break;
	case 'h':file_manager_usage(argv[0]);return 1;
	default:return -1;
	}
	if(argc-optind>1)return -1;
	*path=optind<argc?argv[optind]:NULL;
	return 0;
}

int main(int argc,char**argv){
	gui_window_client client;
	gui_file_manager*manager=NULL;
	file_manager_posix_context backend_context;
	gui_canvas canvas;
	gui_theme theme;
	gui_window_create_options options;
	file_manager_accessibility*accessibility=NULL;
	char*cwd=NULL;
	char wm_socket[sizeof(WM_SOCKET_DEFAULT)+16];
	const char*path=NULL;
	unsigned output=0;
	uint32_t format;
	bool ime_visible=false;
	int parsed,result=1;
	parsed=file_manager_parse_options(argc,argv,&output,&path);
	if(parsed>0)return 0;
	if(parsed<0){file_manager_usage(argv[0]);return 2;}
	if(file_manager_wm_socket(output,wm_socket,sizeof(wm_socket))<0){
		perror("file-manager: window-manager socket");
		return 1;
	}
	(void)gui_i18n_sync_prefs(NULL);
	if(!path){
		if(!(cwd=malloc(GUI_FILE_MANAGER_PATH_MAX))){perror("file-manager");return 1;}
		path=getcwd(cwd,GUI_FILE_MANAGER_PATH_MAX);
	}
	if(!path){perror("file-manager: getcwd");free(cwd);return 1;}
	file_manager_posix_context_init(&backend_context,output);
	gui_theme_load(&theme);
	theme=gui_style_current()->theme;
	gui_window_client_init(&client);
	if(gui_window_client_open(&client,output,true)<0){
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
	if(file_manager_set_title(&client)<0){
		perror("file-manager: set window title");
		goto out_close;
	}
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		/* Centred like the other applications, not in the corner under the panel. */
		.x=client.caps.width>FILE_MANAGER_WINDOW_WIDTH?(client.caps.width-FILE_MANAGER_WINDOW_WIDTH)/2:0,
		.y=client.caps.height>FILE_MANAGER_WINDOW_HEIGHT?(client.caps.height-FILE_MANAGER_WINDOW_HEIGHT)/2:0,
		.width=client.caps.width>FILE_MANAGER_WINDOW_WIDTH?FILE_MANAGER_WINDOW_WIDTH:client.caps.width,
		.height=client.caps.height>FILE_MANAGER_WINDOW_HEIGHT?FILE_MANAGER_WINDOW_HEIGHT:client.caps.height,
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
		manager,gui_file_manager_posix_backend(),&backend_context
	)<0||gui_file_manager_open_directory(manager,path,true)<0){
		perror("file-manager: open directory");
		goto out_manager;
	}
	if(!(accessibility=calloc(1,sizeof(*accessibility)))||
		file_manager_accessibility_init(accessibility)<0){
		perror("file-manager: accessibility");
		goto out_manager;
	}
	free(cwd),cwd=NULL;
	/* The manager may already have resized this window; on a phone it has. */
	if(gui_window_client_sync_mapping(&client)<0||
		file_manager_canvas_init(&client,&canvas)<0){
		perror("file-manager: sync");
		goto out_manager;
	}
	if(file_manager_draw(manager,&client,&canvas,&theme,accessibility)<0){
		perror("file-manager: draw");
		goto out_manager;
	}
	for(;;){
		struct window_event event;
		int event_result;
		if(client.mapping_stale){
			if(gui_window_client_remap(&client)<0||
				file_manager_canvas_init(&client,&canvas)<0||
				file_manager_draw(manager,&client,&canvas,&theme,accessibility)<0)break;
			if(client.mapping_stale)continue;
		}
		while(waitpid(-1,NULL,WNOHANG)>0);
		event_result=gui_window_client_wait_event(
			&client,&event,GUI_I18N_POLL_INTERVAL_MS
		);
		if(event_result<0){
			if(errno==EINTR)continue;
			break;
		}
		{
			bool refresh=gui_i18n_sync_prefs(NULL);
			if(gui_style_update(canvas.width))refresh=true;
			theme=gui_style_current()->theme;
			if(refresh&&(file_manager_set_title(&client)<0||file_manager_draw(
				manager,&client,&canvas,&theme,accessibility
			)<0))break;
		}
		if(!event_result)continue;
		if(event.type==WINDOW_EVENT_DESTROYED)break;
		if(event.type==WINDOW_EVENT_CONFIGURE){
			if(!gui_window_client_event_replaces_buffer(&client,&event))continue;
			if(gui_window_client_remap(&client)<0||
				file_manager_canvas_init(&client,&canvas)<0||
				file_manager_draw(manager,&client,&canvas,&theme,accessibility)<0)break;
			continue;
		}
		{
			int handled=event.type==WINDOW_EVENT_ACCESSIBILITY_ACTION?
				file_manager_accessibility_handle_event(
					accessibility,manager,&event
				):gui_file_manager_handle_window_event(
					manager,&event,canvas.width,canvas.height
				);
			if(handled<0&&errno==EPROTO)break;
			file_manager_sync_ime(manager,&client,wm_socket,&ime_visible);
			if(handled!=0&&file_manager_draw(
				manager,&client,&canvas,&theme,accessibility
			)<0)break;
		}
	}
	result=0;
out_manager:
	if(ime_visible)(void)gui_wm_client_ime_hide(wm_socket);
	if(accessibility){
		file_manager_accessibility_destroy(accessibility);
		free(accessibility);
	}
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
