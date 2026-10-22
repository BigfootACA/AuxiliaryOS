/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/i18n.h>
#include<gui/shell-prefs.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<getopt.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/un.h>

/* FontAwesome glyphs the LVGL symbol set has no name for. */
#define VIEWER_ICON_ROTATE "\xEF\x80\x9E"
#define VIEWER_ICON_ZOOM_IN "\xEF\x80\x8E"
#define VIEWER_ICON_ZOOM_OUT "\xEF\x80\x90"
#define VIEWER_ICON_FIT "\xEF\x81\xA5"
#define VIEWER_ICON_ACTUAL "\xEF\x81\xA6"

/* Window size at SHELL_PREFS_DPI_DEFAULT. */
#define VIEWER_WINDOW_WIDTH 960U
#define VIEWER_WINDOW_HEIGHT 640U

typedef struct viewer_ctx{
	gui_image_viewer viewer;
	lv_obj_t*screen;
	lv_obj_t*title;
	lv_obj_t*fit;
	lv_obj_t*content;
	lv_obj_t*empty;
	lv_obj_t*info;
	lv_obj_t*zoom;
	lv_obj_t*previous;
	lv_obj_t*next;
	lv_obj_t*dialog;
	lv_obj_t*dialog_input;
	/* The decoded picture in LVGL's pixel order, and what it was made from. */
	lv_image_dsc_t picture;
	uint8_t*picture_data;
	const gui_color*picture_source;
	size_t picture_index;
	lv_point_t drag;
	uint32_t last_click;
	char socket_path[UNIX_PATH_MAX];
	uint32_t window_id;
	bool ime_visible;
	bool sync_pending;
}viewer_ctx;

static viewer_ctx viewer_main;

static void viewer_sync(void*unused);

static void viewer_schedule(void){
	if(viewer_main.sync_pending)return;
	viewer_main.sync_pending=true;
	lv_async_call(viewer_sync,NULL);
}

/*
 * The model sizes its view from the whole window of the canvas viewer, less
 * that viewer's chrome; give it a window whose view is this content area.
 */
static void viewer_model_size(uint32_t*width,uint32_t*height){
	int32_t content_width=viewer_main.content?lv_obj_get_width(viewer_main.content):0;
	int32_t content_height=viewer_main.content?lv_obj_get_height(viewer_main.content):0;
	*width=content_width>(int32_t)IMAGE_VIEWER_MIN_WIDTH?(uint32_t)content_width:IMAGE_VIEWER_MIN_WIDTH;
	*height=(content_height>(int32_t)IMAGE_VIEWER_MIN_CONTENT?(uint32_t)content_height:IMAGE_VIEWER_MIN_CONTENT)+
		IMAGE_VIEWER_CHROME_HEIGHT;
}

static void viewer_dispatch(gui_image_viewer_action action){
	uint32_t width,height;
	viewer_model_size(&width,&height);
	(void)gui_image_viewer_dispatch(&viewer_main.viewer,action,width,height);
	viewer_schedule();
}

static void viewer_action_clicked(lv_event_t*event){
	viewer_dispatch((gui_image_viewer_action)(uintptr_t)lv_event_get_user_data(event));
}

static void viewer_fit_clicked(lv_event_t*event){
	(void)event;
	viewer_dispatch(
		viewer_main.viewer.zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT?
			GUI_IMAGE_VIEWER_ACTION_ACTUAL:GUI_IMAGE_VIEWER_ACTION_FIT
	);
}

/* LVGL keeps ARGB8888 as B, G, R, A in memory; the decoders give R, G, B, A. */
static void viewer_convert(void){
	const gui_image_viewer_image*image=&viewer_main.viewer.image;
	size_t count;
	/* A new picture may be decoded into the block the last one freed. */
	if(image->pixels==viewer_main.picture_source&&viewer_main.picture_index==viewer_main.viewer.current&&
		viewer_main.picture.header.w==image->width&&viewer_main.picture.header.h==image->height)return;
	viewer_main.picture_index=viewer_main.viewer.current;
	if(viewer_main.picture_data)lv_image_cache_drop(&viewer_main.picture);
	free(viewer_main.picture_data);
	viewer_main.picture_data=NULL;
	viewer_main.picture_source=image->pixels;
	if(!image->pixels||!image->width||!image->height)return;
	count=(size_t)image->width*image->height;
	if(!(viewer_main.picture_data=malloc(count*4U)))return;
	for(size_t index=0;index<count;index++){
		uint8_t*pixel=viewer_main.picture_data+index*4U;
		pixel[0]=image->pixels[index].blue;
		pixel[1]=image->pixels[index].green;
		pixel[2]=image->pixels[index].red;
		pixel[3]=image->pixels[index].alpha;
	}
	viewer_main.picture=(lv_image_dsc_t){
		.header={
			.magic=LV_IMAGE_HEADER_MAGIC,
			.cf=LV_COLOR_FORMAT_ARGB8888,
			.w=image->width,
			.h=image->height,
			.stride=image->width*4U,
		},
		.data_size=(uint32_t)(count*4U),
		.data=viewer_main.picture_data,
	};
}

/* The picture where the model places it: scaled, turned and panned in the content area. */
static void viewer_draw(lv_event_t*event){
	gui_image_viewer*viewer=&viewer_main.viewer;
	lv_layer_t*layer=lv_event_get_layer(event);
	image_viewer_geometry geometry;
	lv_draw_image_dsc_t image;
	lv_area_t area,target;
	int32_t center_x,center_y;
	if(!viewer_main.picture_data)return;
	lv_obj_get_coords(viewer_main.content,&area);
	if(image_viewer_geometry_compute(
		viewer,(uint32_t)lv_area_get_width(&area),(uint32_t)lv_area_get_height(&area),&geometry
	)<0)return;
	center_x=area.x1+(int32_t)geometry.x+(int32_t)(geometry.width/2U);
	center_y=area.y1+(int32_t)geometry.y+(int32_t)(geometry.height/2U);
	target.x1=center_x-(int32_t)viewer->image.width/2;
	target.y1=center_y-(int32_t)viewer->image.height/2;
	target.x2=target.x1+(int32_t)viewer->image.width-1;
	target.y2=target.y1+(int32_t)viewer->image.height-1;
	lv_draw_image_dsc_init(&image);
	image.src=&viewer_main.picture;
	image.scale_x=image.scale_y=(int32_t)((uint64_t)geometry.zoom_milli*LV_SCALE_NONE/1000U)?:1;
	image.rotation=(int32_t)viewer->rotation*10;
	image.pivot.x=(int32_t)viewer->image.width/2;
	image.pivot.y=(int32_t)viewer->image.height/2;
	image.antialias=1;
	lv_draw_image(layer,&image,&target);
}

/* A mouse drag pans; a double click switches between fit and actual size. */
static void viewer_pointer(lv_event_t*event){
	lv_indev_t*indev=lv_indev_active();
	lv_point_t point;
	uint32_t width,height;
	if(!indev)return;
	lv_indev_get_point(indev,&point);
	switch(lv_event_get_code(event)){
	case LV_EVENT_PRESSED:viewer_main.drag=point;break;
	case LV_EVENT_PRESSING:
		viewer_model_size(&width,&height);
		(void)gui_image_viewer_pan(
			&viewer_main.viewer,point.x-viewer_main.drag.x,point.y-viewer_main.drag.y,width,height
		);
		viewer_main.drag=point;
		lv_obj_invalidate(viewer_main.content);
		break;
	case LV_EVENT_SHORT_CLICKED:
		if(viewer_main.last_click&&lv_tick_elaps(viewer_main.last_click)<=IMAGE_VIEWER_DOUBLE_TAP_MS){
			viewer_main.last_click=0;
			viewer_fit_clicked(NULL);
		}else viewer_main.last_click=lv_tick_get()?:1U;
		break;
	case LV_EVENT_GESTURE:
		/* A swipe turns the page while the whole picture is in view. */
		if(viewer_main.viewer.zoom_mode!=GUI_IMAGE_VIEWER_ZOOM_FIT)break;
		if(lv_indev_get_gesture_dir(indev)==LV_DIR_LEFT)viewer_dispatch(GUI_IMAGE_VIEWER_ACTION_NEXT);
		else if(lv_indev_get_gesture_dir(indev)==LV_DIR_RIGHT)viewer_dispatch(GUI_IMAGE_VIEWER_ACTION_PREVIOUS);
		break;
	default:break;
	}
}

static void viewer_content_resized(lv_event_t*event){
	(void)event;
	viewer_schedule();
}

static void viewer_dialog_open(lv_event_t*event){
	gui_image_viewer*viewer=&viewer_main.viewer;
	const char*text=viewer_main.dialog_input?lv_textarea_get_text(viewer_main.dialog_input):"";
	(void)event;
	if(gui_text_edit_set_text(&viewer->prompt,text,strlen(text))==0)(void)image_viewer_submit_open(viewer);
	viewer_schedule();
}

static void viewer_dialog_cancel(lv_event_t*event){
	(void)event;
	viewer_dispatch(GUI_IMAGE_VIEWER_ACTION_CANCEL);
}

/* The open prompt is the model's state; the dialog follows it. */
static void viewer_draw_dialog(void){
	gui_image_viewer*viewer=&viewer_main.viewer;
	lv_obj_t*button;
	if(viewer->open_dialog==(viewer_main.dialog!=NULL))return;
	if(viewer_main.dialog){
		aux_m3_dialog_close(viewer_main.dialog);
		viewer_main.dialog=NULL;
		viewer_main.dialog_input=NULL;
		return;
	}
	viewer_main.dialog=aux_m3_dialog(NULL,gui_i18n_tr("Open"),NULL);
	viewer_main.dialog_input=lv_textarea_create(lv_msgbox_get_content(viewer_main.dialog));
	lv_textarea_set_one_line(viewer_main.dialog_input,true);
	lv_obj_set_width(viewer_main.dialog_input,LV_PCT(100));
	if(viewer->prompt.text)lv_textarea_set_text(viewer_main.dialog_input,viewer->prompt.text);
	lv_obj_add_event_cb(viewer_main.dialog_input,viewer_dialog_open,LV_EVENT_READY,NULL);
	lv_group_focus_obj(viewer_main.dialog_input);
	button=aux_m3_dialog_action(viewer_main.dialog,gui_i18n_tr("Cancel"));
	lv_obj_add_event_cb(button,viewer_dialog_cancel,LV_EVENT_CLICKED,NULL);
	button=aux_m3_dialog_action(viewer_main.dialog,gui_i18n_tr("Open"));
	lv_obj_add_event_cb(button,viewer_dialog_open,LV_EVENT_CLICKED,NULL);
}

static void viewer_sync_ime(void){
	gui_image_viewer*viewer=&viewer_main.viewer;
	bool requested=viewer->focused&&viewer->open_dialog&&!viewer->quit_requested&&
		viewer_main.window_id!=WINDOW_UAPI_ID_AUTO;
	if(requested==viewer_main.ime_visible)return;
	if(requested)(void)gui_wm_client_ime_show(viewer_main.socket_path,viewer_main.window_id);
	else (void)gui_wm_client_ime_hide(viewer_main.socket_path);
	viewer_main.ime_visible=requested;
}

static void viewer_set_enabled(lv_obj_t*button,bool enabled){
	if(enabled)lv_obj_remove_state(button,LV_STATE_DISABLED);
	else lv_obj_add_state(button,LV_STATE_DISABLED);
}

static const char*viewer_name(void){
	const gui_image_viewer*viewer=&viewer_main.viewer;
	const char*path,*slash;
	if(viewer->path[0])path=viewer->path;
	else if(viewer->path_count)path=viewer->paths[viewer->current];
	else return gui_i18n_tr("Image Viewer");
	slash=strrchr(path,'/');
	return slash&&slash[1]?slash+1:path;
}

static void viewer_sync(void*unused){
	gui_image_viewer*viewer=&viewer_main.viewer;
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	bool loaded=viewer->image.pixels!=NULL;
	char text[96];
	(void)unused;
	viewer_main.sync_pending=false;
	if(!viewer_main.screen)return;
	viewer_convert();
	lv_label_set_text(viewer_main.title,viewer_name());
	if(loaded)lv_obj_add_flag(viewer_main.empty,LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(viewer_main.empty,LV_OBJ_FLAG_HIDDEN);
	lv_label_set_text(
		aux_m3_button_label(viewer_main.fit),
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT?VIEWER_ICON_ACTUAL:VIEWER_ICON_FIT
	);
	viewer_set_enabled(viewer_main.previous,viewer->path_count>1U);
	viewer_set_enabled(viewer_main.next,viewer->path_count>1U);
	if(viewer->status[0]&&viewer->status_code){
		lv_label_set_text(viewer_main.info,viewer->status);
		lv_obj_set_style_text_color(viewer_main.info,scheme->error,0);
	}else{
		if(loaded&&viewer->path_count>1U)snprintf(
			text,sizeof(text),"%zu / %zu    %u x %u    %s",viewer->current+1U,viewer->path_count,
			viewer->image.width,viewer->image.height,gui_image_viewer_format_name(viewer->image.format)
		);
		else if(loaded)snprintf(
			text,sizeof(text),"%u x %u    %s",viewer->image.width,viewer->image.height,
			gui_image_viewer_format_name(viewer->image.format)
		);
		else text[0]=0;
		lv_label_set_text(viewer_main.info,text);
		lv_obj_set_style_text_color(viewer_main.info,scheme->on_surface_variant,0);
	}
	if(loaded){
		lv_area_t area;
		lv_obj_get_coords(viewer_main.content,&area);
		snprintf(text,sizeof(text),"%u%%",(image_viewer_effective_zoom(
			viewer,(uint32_t)lv_area_get_width(&area),(uint32_t)lv_area_get_height(&area)
		)+5U)/10U);
	}else text[0]=0;
	lv_label_set_text(viewer_main.zoom,text);
	lv_obj_invalidate(viewer_main.content);
	viewer_draw_dialog();
	viewer_sync_ime();
}

static lv_obj_t*viewer_button(lv_obj_t*parent,const char*icon,lv_event_cb_t callback,void*user){
	lv_obj_t*button=aux_m3_button(parent,AUX_M3_BUTTON_ICON,icon,NULL);
	lv_group_remove_obj(button);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,user);
	return button;
}

static lv_obj_t*viewer_bar_action(lv_obj_t*bar,const char*icon,lv_event_cb_t callback,void*user){
	lv_obj_t*button=aux_m3_app_bar_action(bar,icon,NULL);
	lv_group_remove_obj(button);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,user);
	return button;
}

static void viewer_build_empty(void){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*icon,*text,*button;
	viewer_main.empty=lv_obj_create(viewer_main.content);
	lv_obj_set_size(viewer_main.empty,LV_PCT(100),LV_PCT(100));
	lv_obj_set_flex_flow(viewer_main.empty,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(viewer_main.empty,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(viewer_main.empty,aux_m3_dp(12),0);
	lv_obj_remove_flag(viewer_main.empty,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(viewer_main.empty,LV_OBJ_FLAG_CLICKABLE);
	icon=lv_label_create(viewer_main.empty);
	lv_label_set_text(icon,LV_SYMBOL_IMAGE);
	lv_obj_set_style_text_font(icon,aux_lv_font_px(56),0);
	lv_obj_set_style_text_color(icon,scheme->outline,0);
	(void)aux_m3_text(viewer_main.empty,AUX_M3_TEXT_TITLE,gui_i18n_tr("No image"));
	text=aux_m3_text(viewer_main.empty,AUX_M3_TEXT_BODY_SMALL,gui_i18n_tr("Open an image from the file manager."));
	aux_m3_text_set_variant(text);
	button=aux_m3_button(viewer_main.empty,AUX_M3_BUTTON_TONAL,LV_SYMBOL_DIRECTORY,gui_i18n_tr("Open"));
	lv_group_remove_obj(button);
	lv_obj_add_event_cb(button,viewer_action_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)GUI_IMAGE_VIEWER_ACTION_OPEN);
}

static void viewer_build(lv_obj_t*screen,void*opaque){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*bar,*bottom,*spacer;
	(void)opaque;
	viewer_main.screen=screen;
	/* A rebuild cleans the screen, but a dialog lives on the top layer. */
	if(viewer_main.dialog)aux_m3_dialog_close(viewer_main.dialog);
	viewer_main.dialog=NULL;
	viewer_main.dialog_input=NULL;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);

	bar=aux_m3_app_bar(screen,NULL,"");
	viewer_main.title=aux_m3_app_bar_title(bar);
	(void)viewer_bar_action(bar,LV_SYMBOL_DIRECTORY,viewer_action_clicked,(void*)(uintptr_t)GUI_IMAGE_VIEWER_ACTION_OPEN);
	(void)viewer_bar_action(bar,VIEWER_ICON_ROTATE,viewer_action_clicked,(void*)(uintptr_t)GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE);
	viewer_main.fit=viewer_bar_action(bar,VIEWER_ICON_ACTUAL,viewer_fit_clicked,NULL);

	viewer_main.content=lv_obj_create(screen);
	lv_obj_set_width(viewer_main.content,LV_PCT(100));
	lv_obj_set_flex_grow(viewer_main.content,1);
	lv_obj_set_style_bg_color(viewer_main.content,scheme->surface_container_lowest,0);
	lv_obj_set_style_bg_opa(viewer_main.content,LV_OPA_COVER,0);
	lv_obj_remove_flag(viewer_main.content,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(viewer_main.content,LV_OBJ_FLAG_GESTURE_BUBBLE);
	lv_obj_add_event_cb(viewer_main.content,viewer_draw,LV_EVENT_DRAW_MAIN,NULL);
	lv_obj_add_event_cb(viewer_main.content,viewer_pointer,LV_EVENT_ALL,NULL);
	lv_obj_add_event_cb(viewer_main.content,viewer_content_resized,LV_EVENT_SIZE_CHANGED,NULL);
	lv_group_remove_obj(viewer_main.content);
	viewer_build_empty();

	bottom=lv_obj_create(screen);
	lv_obj_set_size(bottom,LV_PCT(100),aux_m3_dp(56));
	lv_obj_set_style_bg_color(bottom,scheme->surface_container,0);
	lv_obj_set_style_bg_opa(bottom,LV_OPA_COVER,0);
	lv_obj_set_style_pad_hor(bottom,aux_m3_dp(12),0);
	lv_obj_set_style_pad_column(bottom,aux_m3_dp(4),0);
	lv_obj_set_flex_flow(bottom,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(bottom,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(bottom,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(bottom,LV_OBJ_FLAG_CLICKABLE);
	viewer_main.info=aux_m3_text(bottom,AUX_M3_TEXT_BODY_SMALL,"");
	lv_label_set_long_mode(viewer_main.info,LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(viewer_main.info,1);
	viewer_main.previous=viewer_button(bottom,LV_SYMBOL_LEFT,viewer_action_clicked,(void*)(uintptr_t)GUI_IMAGE_VIEWER_ACTION_PREVIOUS);
	(void)viewer_button(bottom,VIEWER_ICON_ZOOM_OUT,viewer_action_clicked,(void*)(uintptr_t)GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT);
	viewer_main.zoom=aux_m3_text(bottom,AUX_M3_TEXT_LABEL,"");
	lv_obj_set_style_min_width(viewer_main.zoom,aux_m3_dp(56),0);
	lv_obj_set_style_text_align(viewer_main.zoom,LV_TEXT_ALIGN_CENTER,0);
	(void)viewer_button(bottom,VIEWER_ICON_ZOOM_IN,viewer_action_clicked,(void*)(uintptr_t)GUI_IMAGE_VIEWER_ACTION_ZOOM_IN);
	viewer_main.next=viewer_button(bottom,LV_SYMBOL_RIGHT,viewer_action_clicked,(void*)(uintptr_t)GUI_IMAGE_VIEWER_ACTION_NEXT);
	/* The controls sit centred under the picture, the details on the left. */
	spacer=lv_obj_create(bottom);
	lv_obj_set_flex_grow(spacer,1);
	lv_obj_remove_flag(spacer,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_update_layout(screen);
	viewer_sync(NULL);
}

static int viewer_event(const struct window_event*event,void*opaque){
	gui_image_viewer*viewer=&viewer_main.viewer;
	uint32_t width,height;
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->window_id!=WINDOW_UAPI_ID_AUTO)viewer_main.window_id=event->window_id;
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		viewer->focused=true;
		viewer_sync_ime();
		break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_RESET:
		viewer->focused=false;
		viewer->control_pressed=viewer->shift_pressed=viewer->alt_pressed=false;
		viewer_sync_ime();
		break;
	case WINDOW_EVENT_DESTROYED:return AUX_LV_APP_EVENT_QUIT;
	case WINDOW_EVENT_POINTER_AXIS:
		/* The wheel zooms; the picture does not scroll. */
		if(viewer->open_dialog||(event->input.input_code!=REL_WHEEL&&event->input.input_code!=REL_WHEEL_HI_RES))break;
		if(event->input.input_value)viewer_dispatch(
			event->input.input_value>0?GUI_IMAGE_VIEWER_ACTION_ZOOM_IN:GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT
		);
		break;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(event->input.input_type!=EV_KEY||!viewer->focused)break;
		/* The open field types for itself; the window only takes Escape from it. */
		if(viewer->open_dialog){
			if(event->input.input_code==KEY_ESC&&event->input.input_value==1)viewer_dialog_cancel(NULL);
			break;
		}
		viewer_model_size(&width,&height);
		(void)image_viewer_handle_key(viewer,&event->input,width,height);
		viewer_schedule();
		break;
	default:break;
	}
	return viewer->quit_requested?AUX_LV_APP_EVENT_QUIT:AUX_LV_APP_EVENT_NONE;
}

static void viewer_usage(const char*name){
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

static int viewer_parse_unsigned(const char*text,unsigned maximum,unsigned*value){
	char*end;
	unsigned long parsed;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	parsed=strtoul(text,&end,10);
	if(errno||end==text||*end||parsed>maximum){errno=EINVAL;return -1;}
	*value=(unsigned)parsed;
	return 0;
}

static int viewer_wm_socket(unsigned output,char*path,size_t length){
	int written=output?snprintf(path,length,"%s.%u",WM_SOCKET_DEFAULT,output):
		snprintf(path,length,"%s",WM_SOCKET_DEFAULT);
	if(written<0||(size_t)written>=length){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int main(int argc,char**argv){
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"fit",no_argument,NULL,'f'},
		{"actual-size",no_argument,NULL,'1'},
		{"zoom",required_argument,NULL,'z'},
		{"rotate",required_argument,NULL,'r'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.title="Image Viewer",
		.live=true,
		.build=viewer_build,
		.event=viewer_event,
	};
	gui_image_viewer*viewer=&viewer_main.viewer;
	gui_image_viewer_zoom_mode zoom_mode=GUI_IMAGE_VIEWER_ZOOM_FIT;
	unsigned value,zoom_milli=1000U,rotation=0;
	size_t file_count;
	shell_prefs prefs;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:f1z:r:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(viewer_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){viewer_usage(argv[0]);return 2;}
		break;
	case 'f':zoom_mode=GUI_IMAGE_VIEWER_ZOOM_FIT;break;
	case '1':zoom_mode=GUI_IMAGE_VIEWER_ZOOM_ACTUAL;break;
	case 'z':
		if(viewer_parse_unsigned(optarg,3200,&value)<0||!value){viewer_usage(argv[0]);return 2;}
		zoom_mode=GUI_IMAGE_VIEWER_ZOOM_CUSTOM;
		zoom_milli=value*10U;
		break;
	case 'r':
		if(viewer_parse_unsigned(optarg,270,&value)<0||value%90U){viewer_usage(argv[0]);return 2;}
		rotation=value;
		break;
	case 'h':viewer_usage(argv[0]);return 0;
	default:viewer_usage(argv[0]);return 2;
	}
	if(viewer_wm_socket(host.output,viewer_main.socket_path,sizeof(viewer_main.socket_path))<0){
		perror("image-viewer: window-manager socket");
		return 1;
	}
	viewer_main.window_id=WINDOW_UAPI_ID_AUTO;
	if(gui_image_viewer_init(viewer,gui_image_viewer_posix_backend(),NULL)<0){
		perror("image-viewer");
		return 1;
	}
	file_count=(size_t)(argc-optind);
	if(gui_image_viewer_set_files(viewer,(const char*const*)(argv+optind),file_count,0)<0){
		perror("image-viewer: files");
		(void)gui_image_viewer_destroy(viewer);
		return 1;
	}
	viewer->zoom_mode=zoom_mode,viewer->zoom_milli=zoom_milli,viewer->rotation=rotation;
	if(file_count)(void)gui_image_viewer_load_current(viewer);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	{
		/* The base size grows with the density, within the output, and the window opens centred. */
		struct window_ioctl_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(VIEWER_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(VIEWER_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0)perror("image-viewer");
	if(viewer_main.ime_visible)(void)gui_wm_client_ime_hide(viewer_main.socket_path);
	free(viewer_main.picture_data);
	(void)gui_image_viewer_destroy(viewer);
	return rc<0?1:rc;
}
