/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<gui/i18n.h>
#include<lvgl.h>
#include<math.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

const char*image_viewer_title(const gui_image_viewer*viewer){
	const char*path,*slash;
	if(viewer->path[0])path=viewer->path;
	else if(viewer->path_count)path=viewer->paths[viewer->current];
	else return _("Image Viewer");
	slash=strrchr(path,'/');
	return slash&&slash[1]?slash+1:path;
}

void image_viewer_info(const gui_image_viewer*viewer,char*buffer,size_t size){
	bool loaded=viewer->image.pixels!=NULL;
	if(loaded&&viewer->path_count>1U)
		snprintf(buffer,size,"%zu/%zu %ux%u",
			 viewer->current+1U,viewer->path_count,
			 viewer->image.width,viewer->image.height);
	else if(loaded)
		snprintf(buffer,size,"%ux%u %s",
			 viewer->image.width,viewer->image.height,
			 gui_image_viewer_format_name(viewer->image.format));
	else
		buffer[0]=0;
}

/* The picture's area, which every size the model takes is. */
void image_viewer_canvas_size(const image_viewer_canvas*canvas,uint32_t*width,uint32_t*height){
	int32_t content_width=canvas->obj?lv_obj_get_width(canvas->obj):0;
	int32_t content_height=canvas->obj?lv_obj_get_height(canvas->obj):0;
	*width=content_width>0?(uint32_t)content_width:1U;
	*height=content_height>0?(uint32_t)content_height:1U;
}

/* LVGL keeps ARGB8888 as B, G, R, A in memory; the decoders give R, G, B, A. */
static void canvas_convert(image_viewer_canvas*canvas){
	const gui_image_viewer_image*image=&canvas->viewer->image;
	size_t count;
	/* A new picture may be decoded into the block the last one freed. */
	if(image->pixels==canvas->picture_source&&canvas->picture_index==canvas->viewer->current&&
		canvas->picture.header.w==image->width&&canvas->picture.header.h==image->height)return;
	canvas->picture_index=canvas->viewer->current;
	if(canvas->picture_data)lv_image_cache_drop(&canvas->picture);
	free(canvas->picture_data);
	canvas->picture_data=NULL;
	canvas->picture_source=image->pixels;
	if(!image->pixels||!image->width||!image->height)return;
	count=(size_t)image->width*image->height;
	if(!(canvas->picture_data=malloc(count*4U)))return;
	for(size_t index=0;index<count;index++){
		uint8_t*pixel=canvas->picture_data+index*4U;
		pixel[0]=image->pixels[index].blue;
		pixel[1]=image->pixels[index].green;
		pixel[2]=image->pixels[index].red;
		pixel[3]=image->pixels[index].alpha;
	}
	canvas->picture=(lv_image_dsc_t){
		.header={
			.magic=LV_IMAGE_HEADER_MAGIC,
			.cf=LV_COLOR_FORMAT_ARGB8888,
			.w=image->width,
			.h=image->height,
			.stride=image->width*4U,
		},
		.data_size=(uint32_t)(count*4U),
		.data=canvas->picture_data,
	};
}

void image_viewer_canvas_refresh(image_viewer_canvas*canvas){
	canvas_convert(canvas);
	if(canvas->obj)lv_obj_invalidate(canvas->obj);
}

/* The picture where the model places it: scaled, turned and panned in the content area. */
static void canvas_draw(lv_event_t*event){
	image_viewer_canvas*canvas=lv_event_get_user_data(event);
	gui_image_viewer*viewer=canvas->viewer;
	lv_layer_t*layer=lv_event_get_layer(event);
	image_viewer_geometry geometry;
	lv_draw_image_dsc_t image;
	lv_area_t area,target;
	int32_t center_x,center_y;
	if(!canvas->picture_data)return;
	lv_obj_get_coords(lv_event_get_target(event),&area);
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
	image.src=&canvas->picture;
	image.scale_x=image.scale_y=(int32_t)((uint64_t)geometry.zoom_milli*LV_SCALE_NONE/1000U)?:1;
	image.rotation=(int32_t)viewer->rotation*10;
	image.pivot.x=(int32_t)viewer->image.width/2;
	image.pivot.y=(int32_t)viewer->image.height/2;
	image.antialias=1;
	lv_draw_image(layer,&image,&target);
}

/* A mouse drag pans; a double click switches between fit and actual size. */
static void canvas_pointer(lv_event_t*event){
	image_viewer_canvas*canvas=lv_event_get_user_data(event);
	lv_indev_t*indev=lv_indev_active();
	lv_point_t point;
	uint32_t width,height;
	if(!indev)return;
	lv_indev_get_point(indev,&point);
	switch(lv_event_get_code(event)){
	case LV_EVENT_PRESSED:canvas->drag=point;break;
	case LV_EVENT_PRESSING:
		/* Two fingers pinch, and their middle pans; the first one alone does not. */
		if(canvas->pinching){
			canvas->drag=point;
			break;
		}
		image_viewer_canvas_size(canvas,&width,&height);
		(void)gui_image_viewer_pan(
			canvas->viewer,point.x-canvas->drag.x,point.y-canvas->drag.y,width,height
		);
		canvas->drag=point;
		lv_obj_invalidate(canvas->obj);
		break;
	case LV_EVENT_SHORT_CLICKED:
		if(canvas->last_click&&lv_tick_elaps(canvas->last_click)<=IMAGE_VIEWER_DOUBLE_TAP_MS){
			canvas->last_click=0;
			canvas->action(
				canvas->viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT?
					GUI_IMAGE_VIEWER_ACTION_ACTUAL:GUI_IMAGE_VIEWER_ACTION_FIT,
				canvas->opaque
			);
		}else canvas->last_click=lv_tick_get()?:1U;
		break;
	case LV_EVENT_GESTURE:
		/* A swipe turns the page while the whole picture is in view; a pinch does not. */
		if(canvas->viewer->zoom_mode!=GUI_IMAGE_VIEWER_ZOOM_FIT||canvas->pinching)break;
		if(lv_indev_get_gesture_dir(indev)==LV_DIR_LEFT)
			canvas->action(GUI_IMAGE_VIEWER_ACTION_NEXT,canvas->opaque);
		else if(lv_indev_get_gesture_dir(indev)==LV_DIR_RIGHT)
			canvas->action(GUI_IMAGE_VIEWER_ACTION_PREVIOUS,canvas->opaque);
		break;
	default:break;
	}
}

static void canvas_resized(lv_event_t*event){
	image_viewer_canvas*canvas=lv_event_get_user_data(event);
	canvas->changed(canvas->opaque);
}

static void canvas_deleted(lv_event_t*event){
	image_viewer_canvas*canvas=lv_event_get_user_data(event);
	if(canvas->obj==lv_event_get_target(event))canvas->obj=NULL;
}

lv_obj_t*image_viewer_canvas_create(image_viewer_canvas*canvas,lv_obj_t*parent){
	lv_obj_t*obj=lv_obj_create(parent);
	if(!obj)return NULL;
	canvas->obj=obj;
	lv_obj_remove_flag(obj,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(obj,LV_OBJ_FLAG_GESTURE_BUBBLE);
	lv_obj_add_event_cb(obj,canvas_draw,LV_EVENT_DRAW_MAIN,canvas);
	lv_obj_add_event_cb(obj,canvas_pointer,LV_EVENT_ALL,canvas);
	lv_obj_add_event_cb(obj,canvas_resized,LV_EVENT_SIZE_CHANGED,canvas);
	lv_obj_add_event_cb(obj,canvas_deleted,LV_EVENT_DELETE,canvas);
	lv_group_remove_obj(obj);
	return obj;
}

/* The tracked finger in slot, or a free place for it when it comes down; -1 for neither. */
static int canvas_finger(image_viewer_canvas*canvas,uint32_t slot,bool down){
	for(int index=0;index<2;index++)
		if(canvas->fingers[index].down&&canvas->fingers[index].slot==slot)return index;
	for(int index=0;down&&index<2;index++)if(!canvas->fingers[index].down){
		canvas->fingers[index].slot=slot;
		canvas->fingers[index].down=true;
		return index;
	}
	return -1;
}

static float canvas_spread(const image_viewer_canvas*canvas){
	float dx=(float)(canvas->fingers[0].x-canvas->fingers[1].x);
	float dy=(float)(canvas->fingers[0].y-canvas->fingers[1].y);
	return sqrtf(dx*dx+dy*dy);
}

/* Two fingers zoom by how far apart they spread from where they began, and pan by where their middle goes. */
void image_viewer_canvas_touch(image_viewer_canvas*canvas,const struct window_event*event){
	gui_image_viewer*viewer=canvas->viewer;
	uint32_t width,height,zoom;
	int64_t x,y;
	int finger;
	if(event->type==WINDOW_EVENT_TOUCH_CANCEL||(event->flags&WINDOW_EVENT_OVERFLOW)){
		memset(canvas->fingers,0,sizeof(canvas->fingers));
		canvas->pinching=false;
		return;
	}
	if((finger=canvas_finger(canvas,event->input.slot,event->type==WINDOW_EVENT_TOUCH_DOWN))<0)return;
	if(event->type==WINDOW_EVENT_TOUCH_UP){
		canvas->fingers[finger].down=false;
		canvas->pinching=false;
		return;
	}
	canvas->fingers[finger].x=event->input.local_x;
	canvas->fingers[finger].y=event->input.local_y;
	if(!canvas->fingers[0].down||!canvas->fingers[1].down||viewer->open_dialog)return;
	x=(canvas->fingers[0].x+canvas->fingers[1].x)/2;
	y=(canvas->fingers[0].y+canvas->fingers[1].y)/2;
	image_viewer_canvas_size(canvas,&width,&height);
	if(!canvas->pinching){
		if((canvas->pinch_spread=canvas_spread(canvas))<1.0f)return;
		canvas->pinch_zoom=image_viewer_effective_zoom(viewer,width,height);
		canvas->pinch_x=x,canvas->pinch_y=y;
		canvas->pinching=true;
		return;
	}
	zoom=(uint32_t)((float)canvas->pinch_zoom*canvas_spread(canvas)/canvas->pinch_spread);
	if(zoom<GUI_IMAGE_VIEWER_ZOOM_MIN)zoom=GUI_IMAGE_VIEWER_ZOOM_MIN;
	if(zoom>GUI_IMAGE_VIEWER_ZOOM_MAX)zoom=GUI_IMAGE_VIEWER_ZOOM_MAX;
	(void)gui_image_viewer_set_zoom(viewer,zoom,width,height);
	(void)gui_image_viewer_pan(viewer,x-canvas->pinch_x,y-canvas->pinch_y,width,height);
	canvas->pinch_x=x,canvas->pinch_y=y;
	canvas->changed(canvas->opaque);
}

void image_viewer_canvas_release(image_viewer_canvas*canvas){
	if(canvas->picture_data)lv_image_cache_drop(&canvas->picture);
	free(canvas->picture_data);
	canvas->picture_data=NULL;
	canvas->picture_source=NULL;
}
