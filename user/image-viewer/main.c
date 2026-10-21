/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<gui/i18n.h>
#include<gui/window-client.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<getopt.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct image_viewer_options image_viewer_options;

struct image_viewer_options{
	unsigned output;
	uint32_t zoom_milli;
	uint32_t rotation;
	gui_image_viewer_zoom_mode zoom_mode;
};

static gui_image_viewer image_viewer_main_viewer;
static image_viewer_accessibility image_viewer_main_accessibility;

static int image_viewer_wm_socket(unsigned output,char*path,size_t length){
	int written=output?snprintf(path,length,"%s.%u",WM_SOCKET_DEFAULT,output):
		snprintf(path,length,"%s",WM_SOCKET_DEFAULT);
	if(written<0||(size_t)written>=length){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static void image_viewer_sync_ime(
	const gui_image_viewer*viewer,const gui_window_client*client,
	const char*socket_path,bool*visible
){
	bool requested=viewer&&viewer->focused&&viewer->open_dialog&&
		!viewer->quit_requested;
	if(!client||!visible||requested==*visible)return;
	if(requested)(void)gui_wm_client_ime_show(socket_path,client->info.id);
	else (void)gui_wm_client_ime_hide(socket_path);
	*visible=requested;
}

static void image_viewer_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [FILE]...\n"
		"Open BMP, PNG, JPEG, and Netpbm PBM/PGM/PPM images in a graphical viewer.\n\n"
		"  -d, --display=INDEX       use /dev/windowINDEX (default: 0)\n"
		"  -f, --fit                 fit images to the window (default)\n"
		"  -1, --actual-size         show one image pixel per display pixel\n"
		"  -z, --zoom=PERCENT        set initial zoom from 1 to 3200 percent\n"
		"  -r, --rotate=DEGREES      rotate initially by 0, 90, 180, or 270\n"
		"  -h, --help                display this help and exit\n\n"
		"Keys: Left/Right previous or next, +/- zoom, 0 fit, 1 actual size,\n"
		"      R rotate, Ctrl+O open, Ctrl+arrows pan, Home/End first or last, Q quit.\n",
		name
	);
}

static int image_viewer_parse_unsigned(
	const char*text,unsigned maximum,unsigned*value
){
	char*end;
	unsigned long parsed;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	parsed=strtoul(text,&end,10);
	if(errno||end==text||*end||parsed>maximum){errno=EINVAL;return -1;}
	*value=(unsigned)parsed;
	return 0;
}

static int image_viewer_parse_options(
	int argc,char**argv,image_viewer_options*settings,size_t*first_file
){
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"fit",no_argument,NULL,'f'},
		{"actual-size",no_argument,NULL,'1'},
		{"zoom",required_argument,NULL,'z'},
		{"rotate",required_argument,NULL,'r'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	unsigned value;
	int option;
	while((option=getopt_long(argc,argv,"d:f1z:r:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(image_viewer_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&settings->output)<0)
			return -1;
		break;
	case 'f':settings->zoom_mode=GUI_IMAGE_VIEWER_ZOOM_FIT;break;
	case '1':settings->zoom_mode=GUI_IMAGE_VIEWER_ZOOM_ACTUAL;break;
	case 'z':
		if(image_viewer_parse_unsigned(optarg,3200,&value)<0||!value)return -1;
		settings->zoom_mode=GUI_IMAGE_VIEWER_ZOOM_CUSTOM;
		settings->zoom_milli=value*10U;
		break;
	case 'r':
		if(image_viewer_parse_unsigned(optarg,270,&value)<0||value%90U)return -1;
		settings->rotation=value;
		break;
	case 'h':image_viewer_usage(argv[0]);return 1;
	default:return -1;
	}
	*first_file=(size_t)optind;
	return 0;
}

static gui_pixel_format image_viewer_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int image_viewer_canvas_init(gui_window_client*client,gui_canvas*canvas){
	struct window_ioctl_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(client,&info)<0)return -1;
	format=image_viewer_canvas_format(info.format);
	if((int)format<0||info.width>INT32_MAX||info.height>INT32_MAX||
		info.stride>SIZE_MAX||info.buffer_size>SIZE_MAX){errno=ENOTSUP;return -1;}
	/* Chrome metrics follow the window width, so refresh them on every map. */
	(void)gui_style_update(info.width);
	return gui_canvas_init(
		canvas,gui_window_client_pixels(client),(size_t)info.buffer_size,
		info.width,info.height,(size_t)info.stride,format
	);
}

static const char*image_viewer_name(const gui_image_viewer*viewer){
	const char*path,*slash;
	if(viewer->path[0])path=viewer->path;
	else if(viewer->path_count)path=viewer->paths[viewer->current];
	else return NULL;
	slash=strrchr(path,'/');
	return slash&&slash[1]?slash+1:path;
}

static int image_viewer_set_title(
	gui_window_client*client,const gui_image_viewer*viewer
){
	char title[WINDOW_TITLE_MAX];
	const char*name=image_viewer_name(viewer);
	if(!(client->caps.features&WINDOW_FEATURE_TITLE))return 0;
	if(name)snprintf(title,sizeof(title),"%.*s - %s",40,name,gui_i18n_tr("Image Viewer"));
	else strlcpy(title,gui_i18n_tr("Image Viewer"),sizeof(title));
	return gui_window_client_set_title(client,title);
}

static int image_viewer_present(gui_window_client*client,gui_canvas*canvas){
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

static int image_viewer_draw(
	gui_image_viewer*viewer,gui_window_client*client,gui_canvas*canvas,
	const gui_font*font,const gui_theme*theme,
	image_viewer_accessibility*accessibility
){
	gui_rect frame={0,0,canvas->width,canvas->height};
	if(gui_image_viewer_render(viewer,canvas,&frame,font,theme)<0||
		image_viewer_set_title(client,viewer)<0)return -1;
	if(accessibility&&image_viewer_accessibility_publish(
		accessibility,viewer,client,canvas->width,canvas->height
	)<0)return -1;
	return image_viewer_present(client,canvas);
}

int main(int argc,char**argv){
	gui_window_client client;
	gui_canvas canvas;
	gui_theme theme;
	gui_window_create_options create;
	image_viewer_accessibility*accessibility=&image_viewer_main_accessibility;
	image_viewer_options options={
		.zoom_milli=1000,
		.zoom_mode=GUI_IMAGE_VIEWER_ZOOM_FIT,
	};
	const gui_font*font=gui_font_builtin();
	gui_image_viewer*viewer=&image_viewer_main_viewer;
	char wm_socket[sizeof(WM_SOCKET_DEFAULT)+16];
	size_t first_file,file_count;
	uint32_t format;
	int parsed,result=1,saved=0;
	bool initialized=false,window_open=false,ime_visible=false;
	gui_window_client_init(&client);
	parsed=image_viewer_parse_options(argc,argv,&options,&first_file);
	if(parsed>0)return 0;
	if(parsed<0){image_viewer_usage(argv[0]);return 2;}
	if(image_viewer_wm_socket(options.output,wm_socket,sizeof(wm_socket))<0){
		saved=errno;
		goto out;
	}
	(void)gui_i18n_sync_prefs(NULL);
	file_count=(size_t)argc-first_file;
	gui_theme_load(&theme);
	theme=gui_style_current()->theme;
	if(gui_image_viewer_init(viewer,NULL,NULL)<0){saved=errno;goto out;}
	initialized=true;
	if(image_viewer_accessibility_init(accessibility)<0){saved=errno;goto out;}
	if(gui_image_viewer_set_files(
		viewer,(const char*const*)(argv+first_file),file_count,0
	)<0){saved=errno;goto out;}
	if(file_count)(void)gui_image_viewer_load_current(viewer);
	viewer->zoom_mode=options.zoom_mode,viewer->zoom_milli=options.zoom_milli;
	viewer->rotation=options.rotation;
	if(gui_window_client_open(&client,options.output,true)<0){saved=errno;goto out;}
	window_open=true;
	if((client.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT)){saved=ENOTSUP;goto out;}
	format=client.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(client.caps.supported_formats&WINDOW_FORMAT_BIT(format))){saved=ENOTSUP;goto out;}
	if(image_viewer_set_title(&client,viewer)<0){saved=errno;goto out;}
	create=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=client.caps.width>IMAGE_VIEWER_WINDOW_WIDTH?(client.caps.width-IMAGE_VIEWER_WINDOW_WIDTH)/2U:0,
		.y=client.caps.height>IMAGE_VIEWER_WINDOW_HEIGHT?(client.caps.height-IMAGE_VIEWER_WINDOW_HEIGHT)/2U:0,
		.width=client.caps.width>IMAGE_VIEWER_WINDOW_WIDTH?IMAGE_VIEWER_WINDOW_WIDTH:client.caps.width,
		.height=client.caps.height>IMAGE_VIEWER_WINDOW_HEIGHT?IMAGE_VIEWER_WINDOW_HEIGHT:client.caps.height,
		.border_width=1,
		.border_argb=0xff303038,
		.format=format,
		.opacity=UINT8_MAX,
	};
	if(create.width<200U||create.height<IMAGE_VIEWER_CHROME_HEIGHT+48U||
		gui_window_client_create(
			&client,&create,NULL
		)<0||gui_window_client_map(&client)<0||
		/* The manager may already have resized this window. */
		gui_window_client_sync_mapping(&client)<0||image_viewer_canvas_init(
			&client,&canvas
		)<0||image_viewer_draw(
			viewer,&client,&canvas,font,&theme,accessibility
		)<0){saved=errno?:ENOTSUP;goto out;}
	while(!viewer->quit_requested){
		struct window_event event;
		int event_result;
		if(client.mapping_stale){
			if(gui_window_client_remap(&client)<0||
				image_viewer_canvas_init(&client,&canvas)<0||image_viewer_draw(
					viewer,&client,&canvas,font,&theme,accessibility
				)<0){saved=errno;break;}
			if(client.mapping_stale)continue;
		}
		event_result=gui_window_client_wait_event(
			&client,&event,GUI_I18N_POLL_INTERVAL_MS
		);
		if(event_result<0){if(errno==EINTR)continue;saved=errno;break;}
		{
			bool refresh=gui_i18n_sync_prefs(NULL);
			if(gui_style_update(canvas.width))refresh=true;
			theme=gui_style_current()->theme;
			if(refresh&&image_viewer_draw(
				viewer,&client,&canvas,font,&theme,accessibility
			)<0){saved=errno;break;}
		}
		if(!event_result)continue;
		event_result=image_viewer_accessibility_handle_event(
			accessibility,viewer,&event,canvas.width,canvas.height
		);
		if(event.type==WINDOW_EVENT_ACCESSIBILITY_ACTION){
			if(event_result<0){saved=errno;break;}
			image_viewer_sync_ime(viewer,&client,wm_socket,&ime_visible);
			if(event_result>0&&!viewer->quit_requested&&image_viewer_draw(
				viewer,&client,&canvas,font,&theme,accessibility
			)<0){saved=errno;break;}
			continue;
		}
		if(event.type==WINDOW_EVENT_CONFIGURE){
			if(!gui_window_client_event_replaces_buffer(&client,&event))continue;
			if(gui_window_client_remap(&client)<0||
				image_viewer_canvas_init(&client,&canvas)<0){saved=errno;break;}
		}
		event_result=gui_image_viewer_handle_window_event(
			viewer,&event,canvas.width,canvas.height
		);
		if(event_result<0){saved=errno;break;}
		image_viewer_sync_ime(viewer,&client,wm_socket,&ime_visible);
		if(event_result>0&&!viewer->quit_requested&&image_viewer_draw(
			viewer,&client,&canvas,font,&theme,accessibility
		)<0){saved=errno;break;}
	}
	if(!saved)result=0;
out:
	if(ime_visible)(void)gui_wm_client_ime_hide(wm_socket);
	if(client.created&&gui_window_client_destroy(&client)<0&&!saved)saved=errno;
	if(window_open&&gui_window_client_close(&client)<0&&!saved)saved=errno;
	image_viewer_accessibility_destroy(accessibility);
	if(initialized&&gui_image_viewer_destroy(viewer)<0&&!saved)saved=errno;
	if(saved){fprintf(stderr,"image-viewer: %s\n",strerror(saved));result=1;}
	return result;
}
