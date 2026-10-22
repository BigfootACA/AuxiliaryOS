/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static bool image_viewer_backend_valid(const gui_image_viewer_backend_ops*backend){
	return backend&&backend->load;
}

void image_viewer_set_status(gui_image_viewer*viewer,const char*message,int code){
	if(!viewer)return;
	viewer->status_code=code;
	if(message)strlcpy(viewer->status,message,sizeof(viewer->status));
	else viewer->status[0]='\0';
}

void image_viewer_set_operation_error(
	gui_image_viewer*viewer,const char*operation,int code
){
	char message[GUI_IMAGE_VIEWER_STATUS_MAX];
	snprintf(message,sizeof(message),"%.96s failed (%d)",operation,code);
	image_viewer_set_status(viewer,message,code);
}

static void image_viewer_paths_destroy(gui_image_viewer*viewer){
	if(!viewer)return;
	for(size_t index=0;index<viewer->path_count;index++)free(viewer->paths[index]);
	free(viewer->paths);
	viewer->paths=NULL,viewer->path_count=0,viewer->current=0;
}

int gui_image_viewer_init(
	gui_image_viewer*viewer,const gui_image_viewer_backend_ops*backend,
	void*backend_opaque
){
	if(!viewer){errno=EINVAL;return -1;}
	backend=backend?:gui_image_viewer_posix_backend();
	if(!image_viewer_backend_valid(backend)){errno=EINVAL;return -1;}
	memset(viewer,0,sizeof(*viewer));
	viewer->backend=backend,viewer->backend_opaque=backend_opaque;
	viewer->zoom_mode=GUI_IMAGE_VIEWER_ZOOM_FIT;
	viewer->zoom_milli=1000;
	viewer->pointer_action=(gui_image_viewer_action)-1;
	viewer->focused=true;
	if(gui_text_edit_init(
		&viewer->prompt,viewer->prompt_buffer,sizeof(viewer->prompt_buffer),0
	)<0)return -1;
	image_viewer_set_status(viewer,"No image",0);
	return 0;
}

int gui_image_viewer_destroy(gui_image_viewer*viewer){
	if(!viewer)return 0;
	gui_image_viewer_image_destroy(&viewer->image);
	image_viewer_paths_destroy(viewer);
	viewer->backend=NULL,viewer->backend_opaque=NULL;
	return 0;
}

int gui_image_viewer_set_files(
	gui_image_viewer*viewer,const char*const*paths,size_t count,size_t initial
){
	char**copies=NULL;
	if(!viewer||(count&&!paths)||
		(count&&initial>=count)||(!count&&initial)){errno=EINVAL;return -1;}
	if(count>SIZE_MAX/sizeof(*copies)){errno=EOVERFLOW;return -1;}
	if(count&&!(copies=calloc(count,sizeof(*copies))))return -1;
	for(size_t index=0;index<count;index++){
		if(!paths[index]||!paths[index][0]||
			strnlen(paths[index],GUI_IMAGE_VIEWER_PATH_MAX)>=GUI_IMAGE_VIEWER_PATH_MAX){
			errno=paths[index]&&paths[index][0]?ENAMETOOLONG:EINVAL;
			goto fail;
		}
		if(!(copies[index]=strdup(paths[index])))goto fail;
	}
	image_viewer_paths_destroy(viewer);
	gui_image_viewer_image_destroy(&viewer->image);
	viewer->paths=copies,viewer->path_count=count,viewer->current=initial;
	viewer->path[0]='\0',viewer->pan_x=viewer->pan_y=0;
	image_viewer_set_status(viewer,count?"Ready":"No image",0);
	return 0;
fail:
	for(size_t index=0;index<count;index++)free(copies[index]);
	free(copies);
	return -1;
}

static int image_viewer_decode_path(
	gui_image_viewer*viewer,const char*path,gui_image_viewer_image*decoded
){
	uint8_t*data=NULL;
	size_t length=0;
	int saved;
	if(!viewer||!viewer->backend||!path||!decoded){errno=EINVAL;return -1;}
	if(viewer->backend->load(
		viewer->backend_opaque,path,&data,&length,
		GUI_IMAGE_VIEWER_FILE_MAX
	)<0){saved=errno?:EIO;goto fail;}
	if(length>GUI_IMAGE_VIEWER_FILE_MAX||(!data&&length)){
		saved=length>GUI_IMAGE_VIEWER_FILE_MAX?EFBIG:EINVAL;
		goto fail;
	}
	if(gui_image_viewer_decode(data,length,decoded)<0){saved=errno?:EILSEQ;goto fail;}
	free(data);
	return 0;
fail:
	free(data);
	gui_image_viewer_image_destroy(decoded);
	image_viewer_set_operation_error(viewer,"Open image",saved);
	errno=saved;
	return -1;
}

static void image_viewer_commit_image(
	gui_image_viewer*viewer,gui_image_viewer_image*decoded,
	const char*path,size_t index
){
	char status[GUI_IMAGE_VIEWER_STATUS_MAX];
	gui_image_viewer_image_destroy(&viewer->image);
	viewer->image=*decoded,*decoded=(gui_image_viewer_image){0};
	viewer->current=index;
	strlcpy(viewer->path,path,sizeof(viewer->path));
	viewer->pan_x=viewer->pan_y=0;
	snprintf(status,sizeof(status),"%s  %u x %u",
		gui_image_viewer_format_name(viewer->image.format),
		viewer->image.width,viewer->image.height);
	image_viewer_set_status(viewer,status,0);
}

int gui_image_viewer_load_index(gui_image_viewer*viewer,size_t index){
	gui_image_viewer_image decoded={0};
	if(!viewer||!viewer->backend||index>=viewer->path_count){errno=EINVAL;return -1;}
	if(image_viewer_decode_path(viewer,viewer->paths[index],&decoded)<0)return -1;
	image_viewer_commit_image(viewer,&decoded,viewer->paths[index],index);
	return 1;
}

int gui_image_viewer_load_current(gui_image_viewer*viewer){
	if(!viewer||!viewer->path_count){errno=ENOENT;return -1;}
	return gui_image_viewer_load_index(viewer,viewer->current);
}

int gui_image_viewer_open_path(gui_image_viewer*viewer,const char*path){
	gui_image_viewer_image decoded={0};
	char**paths=NULL;
	int saved;
	if(!viewer||!path||!path[0]){saved=EINVAL;goto fail;}
	if(strnlen(path,GUI_IMAGE_VIEWER_PATH_MAX)>=GUI_IMAGE_VIEWER_PATH_MAX){
		saved=ENAMETOOLONG;
		goto fail;
	}
	if(!(paths=calloc(1,sizeof(*paths)))||!(paths[0]=strdup(path))){
		saved=errno?:ENOMEM;
		goto fail;
	}
	if(image_viewer_decode_path(viewer,path,&decoded)<0){
		saved=errno;
		goto fail;
	}
	image_viewer_paths_destroy(viewer);
	viewer->paths=paths,viewer->path_count=1,viewer->current=0;
	image_viewer_commit_image(viewer,&decoded,viewer->paths[0],0);
	return 1;
fail:
	if(paths){free(paths[0]);free(paths);}
	gui_image_viewer_image_destroy(&decoded);
	if(viewer)image_viewer_set_operation_error(viewer,"Open image",saved);
	errno=saved;
	return -1;
}

int image_viewer_submit_open(gui_image_viewer*viewer){
	int result;
	if(!viewer||!viewer->open_dialog){errno=EINVAL;return -1;}
	result=gui_image_viewer_open_path(viewer,viewer->prompt.text);
	if(result<0)return -1;
	viewer->open_dialog=false;
	viewer->pointer_target=IMAGE_VIEWER_POINTER_NONE;
	return result;
}

static void image_viewer_rotated_size(
	const gui_image_viewer*viewer,uint32_t*width,uint32_t*height
){
	if(viewer->rotation==90||viewer->rotation==270)
		*width=viewer->image.height,*height=viewer->image.width;
	else *width=viewer->image.width,*height=viewer->image.height;
}

uint32_t image_viewer_effective_zoom(
	const gui_image_viewer*viewer,uint32_t width,uint32_t height
){
	uint32_t source_width,source_height;
	uint64_t horizontal,vertical,zoom;
	if(!viewer||!viewer->image.pixels||!width||!height)return 1000;
	if(viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_ACTUAL)return 1000;
	if(viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_CUSTOM)
		return viewer->zoom_milli<GUI_IMAGE_VIEWER_ZOOM_MIN?GUI_IMAGE_VIEWER_ZOOM_MIN:
			viewer->zoom_milli>GUI_IMAGE_VIEWER_ZOOM_MAX?GUI_IMAGE_VIEWER_ZOOM_MAX:viewer->zoom_milli;
	image_viewer_rotated_size(viewer,&source_width,&source_height);
	horizontal=(uint64_t)width*1000U/source_width;
	vertical=(uint64_t)height*1000U/source_height;
	zoom=horizontal<vertical?horizontal:vertical;
	if(zoom<GUI_IMAGE_VIEWER_ZOOM_MIN)zoom=GUI_IMAGE_VIEWER_ZOOM_MIN;
	if(zoom>GUI_IMAGE_VIEWER_ZOOM_MAX)zoom=GUI_IMAGE_VIEWER_ZOOM_MAX;
	return (uint32_t)zoom;
}

static void image_viewer_scaled_size(
	const gui_image_viewer*viewer,uint32_t width,uint32_t height,
	uint32_t*source_width,uint32_t*source_height,uint32_t*zoom,
	uint64_t*scaled_width,uint64_t*scaled_height
){
	image_viewer_rotated_size(viewer,source_width,source_height);
	*zoom=image_viewer_effective_zoom(viewer,width,height);
	*scaled_width=((uint64_t)(*source_width)*(*zoom)+999U)/1000U;
	*scaled_height=((uint64_t)(*source_height)*(*zoom)+999U)/1000U;
	if(!*scaled_width)*scaled_width=1;
	if(!*scaled_height)*scaled_height=1;
}

static int64_t image_viewer_pan_limit(uint64_t scaled,uint32_t viewport){
	if(scaled<=viewport)return 0;
	return (int64_t)((scaled-viewport+1U)/2U);
}

int image_viewer_clamp_pan(
	gui_image_viewer*viewer,uint32_t width,uint32_t height
){
	uint32_t source_width,source_height,zoom;
	uint64_t scaled_width,scaled_height;
	int64_t limit_x,limit_y,old_x,old_y;
	if(!viewer||!width||!height){errno=EINVAL;return -1;}
	if(!viewer->image.pixels){viewer->pan_x=viewer->pan_y=0;return 0;}
	image_viewer_scaled_size(
		viewer,width,height,&source_width,&source_height,&zoom,
		&scaled_width,&scaled_height
	);
	(void)source_width,(void)source_height,(void)zoom;
	limit_x=image_viewer_pan_limit(scaled_width,width);
	limit_y=image_viewer_pan_limit(scaled_height,height);
	old_x=viewer->pan_x,old_y=viewer->pan_y;
	if(viewer->pan_x>limit_x)viewer->pan_x=limit_x;
	if(viewer->pan_x<-limit_x)viewer->pan_x=-limit_x;
	if(viewer->pan_y>limit_y)viewer->pan_y=limit_y;
	if(viewer->pan_y<-limit_y)viewer->pan_y=-limit_y;
	return old_x!=viewer->pan_x||old_y!=viewer->pan_y;
}

int image_viewer_geometry_compute(
	gui_image_viewer*viewer,uint32_t width,uint32_t height,
	image_viewer_geometry*geometry
){
	uint32_t zoom,source_width,source_height;
	uint64_t scaled_width,scaled_height;
	if(!viewer||!geometry||!width||!height||!viewer->image.pixels){errno=EINVAL;return -1;}
	if(image_viewer_clamp_pan(viewer,width,height)<0)return -1;
	image_viewer_scaled_size(
		viewer,width,height,&source_width,&source_height,&zoom,
		&scaled_width,&scaled_height
	);
	*geometry=(image_viewer_geometry){
		.x=((int64_t)width-(int64_t)scaled_width)/2+viewer->pan_x,
		.y=((int64_t)height-(int64_t)scaled_height)/2+viewer->pan_y,
		.width=scaled_width,
		.height=scaled_height,
		.source_width=source_width,
		.source_height=source_height,
		.zoom_milli=zoom,
	};
	return 0;
}

/*
 * The chrome's heights come from the style alone, so the model can size its
 * view without laying out the toolbar's labelled buttons.
 */
int image_viewer_content_size(
	uint32_t width,uint32_t height,uint32_t*content_width,uint32_t*content_height
){
	if(!content_width||!content_height||width<IMAGE_VIEWER_MIN_WIDTH||
		height<IMAGE_VIEWER_CHROME_HEIGHT+IMAGE_VIEWER_MIN_CONTENT){
		errno=EINVAL;
		return -1;
	}
	*content_width=width;
	*content_height=height-IMAGE_VIEWER_CHROME_HEIGHT;
	return 0;
}

static int64_t image_viewer_add_saturated(int64_t value,int64_t delta){
	if(delta>0&&value>INT64_MAX-delta)return INT64_MAX;
	if(delta<0&&value<INT64_MIN-delta)return INT64_MIN;
	return value+delta;
}

int gui_image_viewer_pan(
	gui_image_viewer*viewer,int64_t x,int64_t y,
	uint32_t width,uint32_t height
){
	uint32_t content_width,content_height;
	int64_t old_x,old_y;
	if(!viewer||image_viewer_content_size(width,height,&content_width,&content_height)<0)return -1;
	old_x=viewer->pan_x,old_y=viewer->pan_y;
	viewer->pan_x=image_viewer_add_saturated(viewer->pan_x,x);
	viewer->pan_y=image_viewer_add_saturated(viewer->pan_y,y);
	if(image_viewer_clamp_pan(viewer,content_width,content_height)<0)return -1;
	return old_x!=viewer->pan_x||old_y!=viewer->pan_y;
}

int gui_image_viewer_set_zoom(
	gui_image_viewer*viewer,uint32_t zoom_milli,
	uint32_t width,uint32_t height
){
	uint32_t content_width,content_height;
	bool changed;
	int clamped;
	if(!viewer||image_viewer_content_size(width,height,&content_width,&content_height)<0)return -1;
	if(zoom_milli<GUI_IMAGE_VIEWER_ZOOM_MIN)zoom_milli=GUI_IMAGE_VIEWER_ZOOM_MIN;
	if(zoom_milli>GUI_IMAGE_VIEWER_ZOOM_MAX)zoom_milli=GUI_IMAGE_VIEWER_ZOOM_MAX;
	changed=viewer->zoom_mode!=GUI_IMAGE_VIEWER_ZOOM_CUSTOM||viewer->zoom_milli!=zoom_milli;
	viewer->zoom_mode=GUI_IMAGE_VIEWER_ZOOM_CUSTOM;
	viewer->zoom_milli=zoom_milli;
	clamped=image_viewer_clamp_pan(viewer,content_width,content_height);
	if(clamped<0)return -1;
	return changed||clamped;
}

static int image_viewer_zoom_step(
	gui_image_viewer*viewer,bool increase,uint32_t width,uint32_t height
){
	uint32_t current,next,content_width,content_height;
	if(image_viewer_content_size(width,height,&content_width,&content_height)<0)return -1;
	current=image_viewer_effective_zoom(viewer,content_width,content_height);
	if(increase){
		next=current>=GUI_IMAGE_VIEWER_ZOOM_MAX?GUI_IMAGE_VIEWER_ZOOM_MAX:
			(uint32_t)(((uint64_t)current*5U+3U)/4U);
		if(next==current&&next<GUI_IMAGE_VIEWER_ZOOM_MAX)next++;
	}else{
		next=(uint32_t)((uint64_t)current*4U/5U);
		if(next<GUI_IMAGE_VIEWER_ZOOM_MIN)next=GUI_IMAGE_VIEWER_ZOOM_MIN;
		if(next==current&&next>GUI_IMAGE_VIEWER_ZOOM_MIN)next--;
	}
	return gui_image_viewer_set_zoom(viewer,next,width,height);
}

static bool image_viewer_navigation_skippable(int error){
	switch(error){
	case EACCES:
	case EFBIG:
	case EILSEQ:
	case EIO:
	case EISDIR:
	case ENOENT:
	case ENOTDIR:
	case ENOTSUP:
		return true;
	default:
		return false;
	}
}

static int image_viewer_navigate(
	gui_image_viewer*viewer,size_t target,bool forward,size_t attempts
){
	int saved=ENOENT;
	for(size_t attempt=0;attempt<attempts;attempt++){
		int result=gui_image_viewer_load_index(viewer,target);
		if(result>=0)return result;
		saved=errno?:EIO;
		if(!image_viewer_navigation_skippable(saved))return -1;
		if(forward)target=target+1==viewer->path_count?0:target+1;
		else target=target?target-1:viewer->path_count-1;
	}
	errno=saved;
	return -1;
}

int gui_image_viewer_dispatch(
	gui_image_viewer*viewer,gui_image_viewer_action action,
	uint32_t width,uint32_t height
){
	uint32_t content_width,content_height;
	size_t target;
	if(!viewer||action>GUI_IMAGE_VIEWER_ACTION_CANCEL){errno=EINVAL;return -1;}
	switch(action){
	case GUI_IMAGE_VIEWER_ACTION_PREVIOUS:
		if(viewer->path_count<2)return 0;
		target=viewer->current?viewer->current-1:viewer->path_count-1;
		return image_viewer_navigate(viewer,target,false,viewer->path_count-1);
	case GUI_IMAGE_VIEWER_ACTION_NEXT:
		if(viewer->path_count<2)return 0;
		target=viewer->current+1==viewer->path_count?0:viewer->current+1;
		return image_viewer_navigate(viewer,target,true,viewer->path_count-1);
	case GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT:
		return image_viewer_zoom_step(viewer,false,width,height);
	case GUI_IMAGE_VIEWER_ACTION_ZOOM_IN:
		return image_viewer_zoom_step(viewer,true,width,height);
	case GUI_IMAGE_VIEWER_ACTION_FIT:
		viewer->zoom_mode=GUI_IMAGE_VIEWER_ZOOM_FIT;
		viewer->pan_x=viewer->pan_y=0;
		return 1;
	case GUI_IMAGE_VIEWER_ACTION_ACTUAL:
		viewer->zoom_mode=GUI_IMAGE_VIEWER_ZOOM_ACTUAL;
		viewer->zoom_milli=1000,viewer->pan_x=viewer->pan_y=0;
		return 1;
	case GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE:
		viewer->rotation=(viewer->rotation+90U)%360U;
		if(image_viewer_content_size(width,height,&content_width,&content_height)<0)return -1;
		if(viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT)viewer->pan_x=viewer->pan_y=0;
		else if(image_viewer_clamp_pan(viewer,content_width,content_height)<0)return -1;
		return 1;
	case GUI_IMAGE_VIEWER_ACTION_FIRST:
		if(!viewer->path_count)return 0;
		return image_viewer_navigate(viewer,0,true,viewer->path_count);
	case GUI_IMAGE_VIEWER_ACTION_LAST:
		if(!viewer->path_count)return 0;
		return image_viewer_navigate(
			viewer,viewer->path_count-1,false,viewer->path_count
		);
	case GUI_IMAGE_VIEWER_ACTION_QUIT:viewer->quit_requested=true;return 1;
	case GUI_IMAGE_VIEWER_ACTION_OPEN:
		if(gui_text_edit_set_text(
			&viewer->prompt,viewer->path,strlen(viewer->path)
		)<0)return -1;
		viewer->open_dialog=true;
		viewer->pointer_down=false,viewer->pointer_toolbar=false;
		viewer->pointer_panning=false;
		viewer->pointer_action=(gui_image_viewer_action)-1;
		viewer->pointer_target=IMAGE_VIEWER_POINTER_NONE;
		return 1;
	case GUI_IMAGE_VIEWER_ACTION_CANCEL:
		if(!viewer->open_dialog)return 0;
		viewer->open_dialog=false;
		viewer->pointer_down=false,viewer->pointer_target=IMAGE_VIEWER_POINTER_NONE;
		return 1;
	}
	errno=EINVAL;
	return -1;
}
