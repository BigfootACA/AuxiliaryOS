/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<gui/i18n.h>
#include<gui/window-client.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<getopt.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static gui_text_editor text_editor_main_editor;

static int text_editor_wm_socket(unsigned output,char*path,size_t length){
	int written=output?snprintf(path,length,"%s.%u",WM_SOCKET_DEFAULT,output):
		snprintf(path,length,"%s",WM_SOCKET_DEFAULT);
	if(written<0||(size_t)written>=length){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static void text_editor_sync_ime(
	const gui_text_editor*editor,const gui_window_client*client,
	const char*socket_path,bool*visible
){
	bool requested=editor&&editor->focused&&!editor->quit_requested&&
		editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD;
	if(!client||!visible||requested==*visible)return;
	if(requested)(void)gui_wm_client_ime_show(socket_path,client->info.id);
	else (void)gui_wm_client_ime_hide(socket_path);
	*visible=requested;
}

static int text_editor_window_load(
	void*opaque,const char*path,char**data,size_t*length,size_t limit
){
	return gui_text_editor_posix_backend()->load(opaque,path,data,length,limit);
}

static int text_editor_window_save(
	void*opaque,const char*path,const char*data,size_t length
){
	return gui_text_editor_posix_backend()->save(opaque,path,data,length);
}

static int text_editor_window_clipboard_set(void*opaque,const char*text,size_t length){
	return gui_window_client_clipboard_set_text(
		(gui_window_client*)opaque,text,length,NULL
	);
}

static int text_editor_window_clipboard_get(
	void*opaque,char**text,size_t*length,size_t limit
){
	gui_window_client*client=opaque;
	struct window_ioctl_clipboard_status status;
	char*buffer=NULL;
	if(!client||!text||!length){errno=EINVAL;return -1;}
	*text=NULL,*length=0;
	if(gui_window_client_clipboard_query(client,&status)<0)return -1;
	if(!(status.flags&WINDOW_CLIPBOARD_STATUS_OWNED)){
		errno=ENODATA;
		return -1;
	}
	if(status.length>limit||status.length>WINDOW_CLIPBOARD_MAX_SIZE||
		status.length==SIZE_MAX){
		errno=E2BIG;
		return -1;
	}
	if(status.length&&(buffer=malloc((size_t)status.length+1))==NULL)return -1;
	for(unsigned attempt=0;attempt<4;attempt++){
		struct window_ioctl_clipboard_read result;
		if(gui_window_client_clipboard_read_text(
			client,status.generation,buffer,(size_t)status.length,false,&result
		)==0){
			if(result.generation!=status.generation||result.length!=status.length||
				result.copied!=status.length){
				free(buffer);
				errno=EPROTO;
				return -1;
			}
			if(buffer)buffer[result.copied]='\0';
			*text=buffer,*length=(size_t)result.copied;
			return 0;
		}
		if(errno!=EAGAIN&&errno!=ENOSPC)break;
		free(buffer),buffer=NULL;
		if(gui_window_client_clipboard_query(client,&status)<0)break;
		if(!(status.flags&WINDOW_CLIPBOARD_STATUS_OWNED)){
			errno=ENODATA;
			break;
		}
		if(status.length>limit||status.length>WINDOW_CLIPBOARD_MAX_SIZE||
			status.length==SIZE_MAX){
			errno=E2BIG;
			break;
		}
		if(status.length&&(buffer=malloc((size_t)status.length+1))==NULL)break;
	}
	free(buffer);
	return -1;
}

static const gui_text_editor_backend_ops text_editor_window_backend={
	.load=text_editor_window_load,
	.save=text_editor_window_save,
	.clipboard_set=text_editor_window_clipboard_set,
	.clipboard_get=text_editor_window_clipboard_get,
};

static void text_editor_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [FILE]\n"
		"Open a graphical text editor window.\n\n"
		"  -d, --display=INDEX  use /dev/windowINDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int text_editor_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int text_editor_parse_options(
	int argc,char**argv,unsigned*output,const char**path,bool*once
){
	enum{text_editor_opt_once=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,text_editor_opt_once},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	*once=false;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(text_editor_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,output)<0)return -1;
		break;
	case text_editor_opt_once:*once=true;break;
	case 'h':text_editor_usage(argv[0]);return 1;
	default:return -1;
	}
	if(argc-optind>1)return -1;
	*path=optind<argc?argv[optind]:NULL;
	return 0;
}

static gui_pixel_format text_editor_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int text_editor_canvas_init(gui_window_client*client,gui_canvas*canvas){
	struct window_ioctl_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(client,&info)<0)return -1;
	format=text_editor_canvas_format(info.format);
	if((int)format<0||info.width>INT32_MAX||info.height>INT32_MAX||
		info.stride>SIZE_MAX||info.buffer_size>SIZE_MAX){errno=ENOTSUP;return -1;}
	/* Chrome metrics follow the window width, so refresh them on every map. */
	(void)gui_style_update(info.width);
	return gui_canvas_init(
		canvas,gui_window_client_pixels(client),(size_t)info.buffer_size,
		info.width,info.height,(size_t)info.stride,format
	);
}

static int text_editor_present(gui_window_client*client,gui_canvas*canvas){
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

static int text_editor_set_window_title(
	gui_window_client*client,const gui_text_editor*editor
){
	char title[WINDOW_TITLE_MAX];
	const char*name=gui_i18n_tr("Untitled"),*slash;
	if(!(client->caps.features&WINDOW_FEATURE_TITLE))return 0;
	if(editor->path[0]){
		slash=strrchr(editor->path,'/');
		name=slash&&slash[1]?slash+1:editor->path;
	}
	snprintf(title,sizeof(title),"%.*s%s - %s",36,name,
		gui_text_editor_modified(editor)?" *":"",gui_i18n_tr("Text Editor"));
	return gui_window_client_set_title(client,title);
}

static int text_editor_draw(
	gui_text_editor*editor,gui_window_client*client,gui_canvas*canvas,
	const gui_font*font,const gui_theme*theme,
	text_editor_accessibility*accessibility
){
	gui_rect frame={0,0,canvas->width,canvas->height};
	if(gui_text_editor_render(editor,canvas,&frame,font,theme)<0||
		text_editor_set_window_title(client,editor)<0)return -1;
	if(accessibility&&text_editor_accessibility_publish(
		accessibility,editor,client,canvas->width,canvas->height
	)<0)return -1;
	return text_editor_present(client,canvas);
}

static int text_editor_open_initial(gui_text_editor*editor,const char*path){
	if(!path)return 0;
	if(gui_text_editor_open_document(editor,path)>=0)return 0;
	if(errno!=ENOENT)return -1;
	if(strnlen(path,sizeof(editor->path))>=sizeof(editor->path)){
		errno=ENAMETOOLONG;
		return -1;
	}
	strlcpy(editor->path,path,sizeof(editor->path));
	text_editor_set_status(editor,"New document",0);
	return 0;
}

int main(int argc,char**argv){
	gui_window_client client;
	gui_canvas canvas;
	gui_theme theme;
	gui_window_create_options options;
	const gui_font*font=gui_font_builtin();
	const char*path=NULL;
	char wm_socket[sizeof(WM_SOCKET_DEFAULT)+16];
	unsigned output=0;
	uint32_t format;
	int parsed,result=1,saved=0;
	bool editor_initialized=false,window_open=false,ime_visible=false,once=false;
	text_editor_accessibility*accessibility=NULL;
	gui_text_editor*editor=&text_editor_main_editor;
	parsed=text_editor_parse_options(argc,argv,&output,&path,&once);
	if(parsed>0)return 0;
	if(parsed<0){text_editor_usage(argv[0]);return 2;}
	if(text_editor_wm_socket(output,wm_socket,sizeof(wm_socket))<0){
		fprintf(stderr,"text-editor: %s\n",strerror(errno));
		return 1;
	}
	(void)gui_i18n_sync_prefs(NULL);
	gui_window_client_init(&client);
	gui_theme_load(&theme);
	theme=gui_style_current()->theme;
	if(gui_text_editor_init(editor,&text_editor_window_backend,&client)<0){saved=errno;goto out;}
	editor_initialized=true;
	editor->focused=false;
	if(!(accessibility=calloc(1,sizeof(*accessibility)))||
		text_editor_accessibility_init(accessibility)<0){saved=errno?:ENOMEM;goto out;}
	if(text_editor_open_initial(editor,path)<0){saved=errno;goto out;}
	if(gui_window_client_open(&client,output,true)<0){saved=errno;goto out;}
	window_open=true;
	if((client.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT)){saved=ENOTSUP;goto out;}
	if((client.caps.features&WINDOW_FEATURE_TITLE)&&
		gui_window_client_set_title(&client,gui_i18n_tr("Text Editor"))<0){saved=errno;goto out;}
	format=client.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(client.caps.supported_formats&WINDOW_FORMAT_BIT(format))){saved=ENOTSUP;goto out;}
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=client.caps.width>TEXT_EDITOR_WINDOW_WIDTH?(client.caps.width-TEXT_EDITOR_WINDOW_WIDTH)/2:0,
		.y=client.caps.height>TEXT_EDITOR_WINDOW_HEIGHT?(client.caps.height-TEXT_EDITOR_WINDOW_HEIGHT)/2:0,
		.width=client.caps.width>TEXT_EDITOR_WINDOW_WIDTH?TEXT_EDITOR_WINDOW_WIDTH:client.caps.width,
		.height=client.caps.height>TEXT_EDITOR_WINDOW_HEIGHT?TEXT_EDITOR_WINDOW_HEIGHT:client.caps.height,
		.border_width=1,
		.border_argb=0xff303030,
		.format=format,
		.opacity=UINT8_MAX,
	};
	errno=0;
	if(options.width<240||options.height<160||gui_window_client_create(
		&client,&options,NULL
	)<0||gui_window_client_map(&client)<0||
	/* The manager may already have resized this window. */
	gui_window_client_sync_mapping(&client)<0||text_editor_canvas_init(
		&client,&canvas
	)<0||text_editor_draw(
		editor,&client,&canvas,font,&theme,accessibility
	)<0){saved=errno?:ENOTSUP;goto out;}
	while(!once&&!editor->quit_requested){
		struct window_event event;
		int event_result;
		if(client.mapping_stale){
			if(gui_window_client_remap(&client)<0||
				text_editor_canvas_init(&client,&canvas)<0||text_editor_draw(
					editor,&client,&canvas,font,&theme,accessibility
				)<0){saved=errno;break;}
			if(client.mapping_stale)continue;
		}
		event_result=gui_window_client_wait_event(
			&client,&event,GUI_I18N_POLL_INTERVAL_MS
		);
		if(event_result<0){
			if(errno==EINTR)continue;
			saved=errno;
			break;
		}
		{
			bool refresh=gui_i18n_sync_prefs(NULL);
			if(gui_style_update(canvas.width))refresh=true;
			theme=gui_style_current()->theme;
			if(refresh&&text_editor_draw(
				editor,&client,&canvas,font,&theme,accessibility
			)<0){saved=errno;break;}
		}
		if(!event_result)continue;
		event_result=text_editor_accessibility_handle_event(
			accessibility,editor,&event,canvas.width,canvas.height
		);
		if(event.type==WINDOW_EVENT_ACCESSIBILITY_ACTION){
			if(event_result<0){saved=errno;break;}
			text_editor_sync_ime(editor,&client,wm_socket,&ime_visible);
			if(event_result>0&&!editor->quit_requested&&text_editor_draw(
				editor,&client,&canvas,font,&theme,accessibility
			)<0){saved=errno;break;}
			continue;
		}
		if(event.type==WINDOW_EVENT_CONFIGURE){
			if(!gui_window_client_event_replaces_buffer(&client,&event))continue;
			if(gui_window_client_remap(&client)<0||
				text_editor_canvas_init(&client,&canvas)<0){saved=errno;break;}
		}
		event_result=gui_text_editor_handle_window_event(
			editor,&event,canvas.width,canvas.height,font
		);
		if(event_result<0){saved=errno;break;}
		text_editor_sync_ime(editor,&client,wm_socket,&ime_visible);
		if(event_result>0&&!editor->quit_requested&&text_editor_draw(
			editor,&client,&canvas,font,&theme,accessibility
		)<0){saved=errno;break;}
	}
	/* Closing the window from its frame answers ENODEV until the destroyed event is read. */
	if(saved==ENODEV)saved=0;
	if(!saved)result=0;
out:
	if(ime_visible)(void)gui_wm_client_ime_hide(wm_socket);
	if(client.created&&gui_window_client_destroy(&client)<0&&!saved)saved=errno;
	if(window_open&&gui_window_client_close(&client)<0&&!saved)saved=errno;
	if(accessibility){
		text_editor_accessibility_destroy(accessibility);
		free(accessibility);
	}
	if(editor_initialized&&gui_text_editor_destroy(editor)<0&&!saved)saved=errno;
	if(saved){fprintf(stderr,"text-editor: %s\n",strerror(saved));result=1;}
	return result;
}
