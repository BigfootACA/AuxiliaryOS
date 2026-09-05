/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/canvas.h>
#include"canvas-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

static gui_rect gui_canvas_bounds(const gui_canvas*canvas){
	return (gui_rect){0,0,canvas->width,canvas->height};
}

size_t gui_canvas_bytes_per_pixel(gui_pixel_format format){
	switch(format){
	case GUI_PIXEL_ARGB8888:
	case GUI_PIXEL_XRGB8888:return 4;
	case GUI_PIXEL_RGB565:return 2;
	default:return 0;
	}
}

int gui_canvas_required_size(
	uint32_t width,uint32_t height,size_t stride,
	gui_pixel_format format,size_t*size
){
	size_t bytes=gui_canvas_bytes_per_pixel(format),minimum;
	if(!size||!width||!height||!bytes){errno=EINVAL;return -1;}
	if(width>SIZE_MAX/bytes){errno=EOVERFLOW;return -1;}
	minimum=(size_t)width*bytes;
	if(stride<minimum){errno=EINVAL;return -1;}
	if(height>SIZE_MAX/stride){errno=EOVERFLOW;return -1;}
	*size=(size_t)height*stride;
	return 0;
}

int gui_canvas_init(
	gui_canvas*canvas,void*buffer,size_t buffer_size,
	uint32_t width,uint32_t height,size_t stride,
	gui_pixel_format format
){
	size_t required;
	if(!canvas||!buffer){errno=EINVAL;return -1;}
	if(width>INT32_MAX||height>INT32_MAX){errno=EOVERFLOW;return -1;}
	if(gui_canvas_required_size(width,height,stride,format,&required)<0)return -1;
	if(buffer_size<required){errno=ENOSPC;return -1;}
	*canvas=(gui_canvas){
		.pixels=buffer,
		.buffer_size=buffer_size,
		.stride=stride,
		.width=width,
		.height=height,
		.format=format,
		.clip={0,0,width,height},
	};
	return 0;
}

bool gui_canvas_valid(const gui_canvas*canvas){
	size_t required;
	if(!canvas||!canvas->pixels)return false;
	if(canvas->width>INT32_MAX||canvas->height>INT32_MAX)return false;
	if(gui_canvas_required_size(
		canvas->width,canvas->height,canvas->stride,canvas->format,&required
	)<0||canvas->buffer_size<required)return false;
	if(canvas->clip.x<0||canvas->clip.y<0)return false;
	return (uint64_t)canvas->clip.x+canvas->clip.width<=canvas->width&&
		(uint64_t)canvas->clip.y+canvas->clip.height<=canvas->height;
}

int gui_canvas_set_clip(gui_canvas*canvas,const gui_rect*clip){
	gui_rect bounds,clipped;
	if(!gui_canvas_valid(canvas)){errno=EINVAL;return -1;}
	bounds=gui_canvas_bounds(canvas);
	if(!clip)clipped=bounds;
	else if(!gui_rect_intersect(clip,&bounds,&clipped))clipped=(gui_rect){0,0,0,0};
	canvas->clip=clipped;
	return 0;
}

int gui_canvas_get_clip(const gui_canvas*canvas,gui_rect*clip){
	if(!gui_canvas_valid(canvas)||!clip){errno=EINVAL;return -1;}
	*clip=canvas->clip;
	return 0;
}

static gui_color gui_blend(gui_color source,gui_color destination){
	uint32_t inverse=255-source.alpha;
	uint32_t alpha=(uint32_t)source.alpha*255+(uint32_t)destination.alpha*inverse;
	if(source.alpha==255)return source;
	if(!source.alpha)return destination;
	return (gui_color){
		(uint8_t)(((uint32_t)source.red*source.alpha*255+
			(uint32_t)destination.red*destination.alpha*inverse+alpha/2)/alpha),
		(uint8_t)(((uint32_t)source.green*source.alpha*255+
			(uint32_t)destination.green*destination.alpha*inverse+alpha/2)/alpha),
		(uint8_t)(((uint32_t)source.blue*source.alpha*255+
			(uint32_t)destination.blue*destination.alpha*inverse+alpha/2)/alpha),
		(uint8_t)((alpha+127)/255),
	};
}

static gui_color gui_canvas_read(const gui_canvas*canvas,uint32_t x,uint32_t y){
	const uint8_t*pixel=canvas->pixels+(size_t)y*canvas->stride+
		(size_t)x*gui_canvas_bytes_per_pixel(canvas->format);
	switch(canvas->format){
	case GUI_PIXEL_ARGB8888:return (gui_color){pixel[1],pixel[2],pixel[3],pixel[0]};
	case GUI_PIXEL_XRGB8888:return (gui_color){pixel[1],pixel[2],pixel[3],255};
	case GUI_PIXEL_RGB565:{
		uint16_t value=(uint16_t)pixel[0]|(uint16_t)pixel[1]<<8;
		uint8_t red=(uint8_t)((value>>11)&0x1f),green=(uint8_t)((value>>5)&0x3f),blue=(uint8_t)(value&0x1f);
		return (gui_color){(uint8_t)((red<<3)|(red>>2)),(uint8_t)((green<<2)|(green>>4)),(uint8_t)((blue<<3)|(blue>>2)),255};
	}
	default:return GUI_COLOR_TRANSPARENT;
	}
}

static void gui_canvas_write(gui_canvas*canvas,uint32_t x,uint32_t y,gui_color color){
	uint8_t*pixel=canvas->pixels+(size_t)y*canvas->stride+
		(size_t)x*gui_canvas_bytes_per_pixel(canvas->format);
	gui_color output=color.alpha==255?color:gui_blend(color,gui_canvas_read(canvas,x,y));
	switch(canvas->format){
	case GUI_PIXEL_ARGB8888:
		pixel[0]=output.alpha,pixel[1]=output.red,pixel[2]=output.green,pixel[3]=output.blue;
		break;
	case GUI_PIXEL_XRGB8888:
		pixel[0]=255,pixel[1]=output.red,pixel[2]=output.green,pixel[3]=output.blue;
		break;
	case GUI_PIXEL_RGB565:{
		uint16_t value=(uint16_t)(((uint16_t)(output.red>>3)<<11)|((uint16_t)(output.green>>2)<<5)|(output.blue>>3));
		pixel[0]=(uint8_t)value,pixel[1]=(uint8_t)(value>>8);
		break;
	}
	default:break;
	}
}

static void gui_canvas_store(gui_canvas*canvas,uint32_t x,uint32_t y,gui_color color){
	uint8_t*pixel=canvas->pixels+(size_t)y*canvas->stride+
		(size_t)x*gui_canvas_bytes_per_pixel(canvas->format);
	switch(canvas->format){
	case GUI_PIXEL_ARGB8888:
		pixel[0]=color.alpha,pixel[1]=color.red,pixel[2]=color.green,pixel[3]=color.blue;
		break;
	case GUI_PIXEL_XRGB8888:
		pixel[0]=255,pixel[1]=color.red,pixel[2]=color.green,pixel[3]=color.blue;
		break;
	case GUI_PIXEL_RGB565:{
		uint16_t value=(uint16_t)(((uint16_t)(color.red>>3)<<11)|((uint16_t)(color.green>>2)<<5)|(color.blue>>3));
		pixel[0]=(uint8_t)value,pixel[1]=(uint8_t)(value>>8);
		break;
	}
	default:break;
	}
}

static void gui_canvas_store_span(
	gui_canvas*canvas,uint32_t x,uint32_t y,uint32_t width,gui_color color
){
	size_t pixel_size=gui_canvas_bytes_per_pixel(canvas->format);
	size_t bytes=(size_t)width*pixel_size,filled=pixel_size;
	uint8_t*destination=canvas->pixels+(size_t)y*canvas->stride+(size_t)x*pixel_size;
	gui_canvas_store(canvas,x,y,color);
	while(filled<bytes){
		size_t amount=filled<bytes-filled?filled:bytes-filled;
		memcpy(destination+filled,destination,amount);
		filled+=amount;
	}
}

int gui_canvas_mark_damage(gui_canvas*canvas,const gui_rect*rect){
	gui_rect clipped,bounds;
	if(!gui_canvas_valid(canvas)||!rect){errno=EINVAL;return -1;}
	bounds=gui_canvas_bounds(canvas);
	if(!gui_rect_intersect(rect,&bounds,&clipped))return 0;
	canvas->damage=canvas->damage_valid?gui_rect_union(&canvas->damage,&clipped):clipped;
	canvas->damage_valid=true;
	return 0;
}

bool gui_canvas_take_damage(gui_canvas*canvas,gui_rect*rect){
	if(!canvas||!canvas->damage_valid)return false;
	if(rect)*rect=canvas->damage;
	canvas->damage=(gui_rect){0,0,0,0};
	canvas->damage_valid=false;
	return true;
}

int gui_canvas_restore_damage(gui_canvas*canvas,const gui_rect*rect){
	return gui_canvas_mark_damage(canvas,rect);
}

int gui_canvas_put_pixel(gui_canvas*canvas,int32_t x,int32_t y,gui_color color){
	gui_rect damage={x,y,1,1};
	if(!gui_canvas_valid(canvas)){errno=EINVAL;return -1;}
	if(x<0||y<0||(uint32_t)x>=canvas->width||(uint32_t)y>=canvas->height)return 0;
	if(!gui_rect_contains(&canvas->clip,(gui_point){x,y}))return 0;
	gui_canvas_write(canvas,(uint32_t)x,(uint32_t)y,color);
	return gui_canvas_mark_damage(canvas,&damage);
}

int gui_canvas_get_pixel(const gui_canvas*canvas,int32_t x,int32_t y,gui_color*color){
	if(!gui_canvas_valid(canvas)||!color){errno=EINVAL;return -1;}
	if(x<0||y<0||(uint32_t)x>=canvas->width||(uint32_t)y>=canvas->height){errno=ERANGE;return -1;}
	*color=gui_canvas_read(canvas,(uint32_t)x,(uint32_t)y);
	return 0;
}

int gui_canvas_blend_mask(
	gui_canvas*canvas,gui_point position,const uint8_t*mask,size_t mask_size,
	size_t stride,uint32_t width,uint32_t height,gui_color color
){
	int64_t left=position.x,top=position.y;
	int64_t right,bottom,clip_right,clip_bottom;
	size_t source_x=0,source_y=0,required;
	gui_rect damage;
	bool changed=false;
	if(!gui_canvas_valid(canvas)){errno=EINVAL;return -1;}
	if(!width||!height)return 0;
	if(!mask||stride<width){errno=EINVAL;return -1;}
	if((size_t)(height-1)>(SIZE_MAX-width)/stride){errno=EOVERFLOW;return -1;}
	required=(size_t)(height-1)*stride+width;
	if(required>mask_size){errno=ENOSPC;return -1;}
	right=left+width,bottom=top+height;
	clip_right=(int64_t)canvas->clip.x+canvas->clip.width;
	clip_bottom=(int64_t)canvas->clip.y+canvas->clip.height;
	if(left<canvas->clip.x)source_x=(size_t)((int64_t)canvas->clip.x-left),left=canvas->clip.x;
	if(top<canvas->clip.y)source_y=(size_t)((int64_t)canvas->clip.y-top),top=canvas->clip.y;
	if(right>clip_right)right=clip_right;
	if(bottom>clip_bottom)bottom=clip_bottom;
	if(right<=left||bottom<=top)return 0;
	for(size_t y=0;y<(size_t)(bottom-top);y++)for(size_t x=0;x<(size_t)(right-left);x++){
		uint8_t coverage=mask[(source_y+y)*stride+source_x+x];
		gui_color blended=color;
		if(!coverage)continue;
		blended.alpha=(uint8_t)(((unsigned)color.alpha*coverage+127U)/255U);
		if(!blended.alpha)continue;
		gui_canvas_write(canvas,(uint32_t)(left+(int64_t)x),(uint32_t)(top+(int64_t)y),blended);
		changed=true;
	}
	if(!changed)return 0;
	damage=(gui_rect){(int32_t)left,(int32_t)top,
		(uint32_t)(right-left),(uint32_t)(bottom-top)};
	return gui_canvas_mark_damage(canvas,&damage);
}

static int gui_canvas_fill_box(
	gui_canvas*canvas,int64_t left,int64_t top,int64_t right,int64_t bottom,
	gui_color color
){
	gui_rect clipped;
	int64_t clip_right=(int64_t)canvas->clip.x+canvas->clip.width;
	int64_t clip_bottom=(int64_t)canvas->clip.y+canvas->clip.height;
	if(left<canvas->clip.x)left=canvas->clip.x;
	if(top<canvas->clip.y)top=canvas->clip.y;
	if(right>clip_right)right=clip_right;
	if(bottom>clip_bottom)bottom=clip_bottom;
	if(right<=left||bottom<=top)return 0;
	clipped=(gui_rect){(int32_t)left,(int32_t)top,
		(uint32_t)(right-left),(uint32_t)(bottom-top)};
	if(color.alpha==255){
		size_t pixel_size=gui_canvas_bytes_per_pixel(canvas->format);
		size_t bytes=(size_t)clipped.width*pixel_size;
		uint8_t*first=canvas->pixels+(size_t)clipped.y*canvas->stride+
			(size_t)clipped.x*pixel_size;
		gui_canvas_store_span(canvas,(uint32_t)clipped.x,(uint32_t)clipped.y,clipped.width,color);
		for(uint32_t y=1;y<clipped.height;y++)
			memcpy(first+(size_t)y*canvas->stride,first,bytes);
	}else for(uint32_t y=0;y<clipped.height;y++)for(uint32_t x=0;x<clipped.width;x++)
		gui_canvas_write(canvas,(uint32_t)clipped.x+x,(uint32_t)clipped.y+y,color);
	return gui_canvas_mark_damage(canvas,&clipped);
}

int gui_canvas_fill_rect(gui_canvas*canvas,const gui_rect*rect,gui_color color){
	if(!gui_canvas_valid(canvas)||!rect){errno=EINVAL;return -1;}
	return gui_canvas_fill_box(canvas,rect->x,rect->y,
		(int64_t)rect->x+rect->width,(int64_t)rect->y+rect->height,color);
}

int gui_canvas_clear(gui_canvas*canvas,gui_color color){
	gui_rect bounds;
	size_t bytes;
	if(!gui_canvas_valid(canvas)){errno=EINVAL;return -1;}
	bounds=gui_canvas_bounds(canvas);
	bytes=(size_t)canvas->width*gui_canvas_bytes_per_pixel(canvas->format);
	gui_canvas_store_span(canvas,0,0,canvas->width,color);
	for(uint32_t y=1;y<canvas->height;y++)
		memcpy(canvas->pixels+(size_t)y*canvas->stride,canvas->pixels,bytes);
	return gui_canvas_mark_damage(canvas,&bounds);
}

int gui_canvas_stroke_rect(
	gui_canvas*canvas,const gui_rect*rect,uint32_t width,gui_color color
){
	int64_t left,top,right,bottom;
	if(!gui_canvas_valid(canvas)||!rect){errno=EINVAL;return -1;}
	if(!width||gui_rect_empty(rect))return 0;
	if((uint64_t)width*2>=rect->width||(uint64_t)width*2>=rect->height)
		return gui_canvas_fill_rect(canvas,rect,color);
	left=rect->x,top=rect->y,right=left+rect->width,bottom=top+rect->height;
	if(gui_canvas_fill_box(canvas,left,top,right,top+width,color)<0)return -1;
	if(gui_canvas_fill_box(canvas,left,bottom-width,right,bottom,color)<0)return -1;
	if(gui_canvas_fill_box(canvas,left,top+width,left+width,bottom-width,color)<0)return -1;
	return gui_canvas_fill_box(canvas,right-width,top+width,right,bottom-width,color);
}

static uint32_t gui_canvas_clamp_radius(const gui_rect*rect,uint32_t radius){
	uint32_t limit;
	if(!radius||gui_rect_empty(rect))return 0;
	limit=rect->width<rect->height?rect->width/2:rect->height/2;
	return radius>limit?limit:radius;
}

static bool gui_canvas_in_disk(
	int64_t x,int64_t y,int64_t center_x,int64_t center_y,uint32_t radius
){
	int64_t dx=x-center_x,dy=y-center_y;
	return dx*dx+dy*dy<=(int64_t)radius*(int64_t)radius;
}

static bool gui_canvas_in_round_rect(
	int64_t x,int64_t y,int64_t left,int64_t top,int64_t right,int64_t bottom,
	uint32_t radius
){
	if(x<left||x>=right||y<top||y>=bottom)return false;
	if(x>=left+(int64_t)radius&&x<right-(int64_t)radius)return true;
	if(y>=top+(int64_t)radius&&y<bottom-(int64_t)radius)return true;
	if(x<left+(int64_t)radius&&y<top+(int64_t)radius)
		return gui_canvas_in_disk(x,y,left+radius,top+radius,radius);
	if(x>=right-(int64_t)radius&&y<top+(int64_t)radius)
		return gui_canvas_in_disk(x,y,right-1-radius,top+radius,radius);
	if(x<left+(int64_t)radius&&y>=bottom-(int64_t)radius)
		return gui_canvas_in_disk(x,y,left+radius,bottom-1-radius,radius);
	return gui_canvas_in_disk(x,y,right-1-radius,bottom-1-radius,radius);
}

static uint32_t gui_canvas_round_offset(uint32_t radius,uint32_t distance){
	uint64_t radius_squared=(uint64_t)radius*radius;
	uint64_t distance_squared=(uint64_t)distance*distance;
	uint32_t offset=0;
	if(distance_squared>=radius_squared)return 0;
	while((uint64_t)(offset+1U)*(offset+1U)<=radius_squared-distance_squared)offset++;
	return offset;
}

static void gui_canvas_round_row_span(
	int64_t y,int64_t top,int64_t bottom,int64_t left,int64_t right,
	uint32_t radius,int64_t*start,int64_t*end
){
	uint32_t distance,offset;
	if(y<top+(int64_t)radius){
		distance=(uint32_t)(top+(int64_t)radius-1-y);
		offset=gui_canvas_round_offset(radius,distance);
		*start=left+(int64_t)radius-offset;
		*end=right-(int64_t)radius+offset;
	}else if(y>=bottom-(int64_t)radius){
		distance=(uint32_t)(y-(bottom-1-(int64_t)radius));
		offset=gui_canvas_round_offset(radius,distance);
		*start=left+(int64_t)radius-offset;
		*end=right-(int64_t)radius+offset;
	}else{
		*start=left;
		*end=right;
	}
}

static void gui_canvas_write_round_span(
	gui_canvas*canvas,int64_t y,int64_t start,int64_t end,gui_color color
){
	int64_t clip_left=canvas->clip.x;
	int64_t clip_right=(int64_t)canvas->clip.x+canvas->clip.width;
	if(start<clip_left)start=clip_left;
	if(end>clip_right)end=clip_right;
	if(end<=start)return;
	if(color.alpha==255){
		gui_canvas_store_span(
			canvas,(uint32_t)start,(uint32_t)y,(uint32_t)(end-start),color
		);
		return;
	}
	for(int64_t x=start;x<end;x++)
		gui_canvas_write(canvas,(uint32_t)x,(uint32_t)y,color);
}

int gui_canvas_fill_round_rect(
	gui_canvas*canvas,const gui_rect*rect,uint32_t radius,gui_color color
){
	uint32_t clamped;
	int64_t left,top,right,bottom,y,start,end;
	gui_rect clipped;
	int64_t clip_left,clip_top,clip_right,clip_bottom;

	if(!gui_canvas_valid(canvas)||!rect){errno=EINVAL;return -1;}
	clamped=gui_canvas_clamp_radius(rect,radius);
	if(!clamped)return gui_canvas_fill_rect(canvas,rect,color);
	left=rect->x,top=rect->y,right=left+rect->width,bottom=top+rect->height;
	clip_left=canvas->clip.x;
	clip_top=canvas->clip.y;
	clip_right=(int64_t)canvas->clip.x+canvas->clip.width;
	clip_bottom=(int64_t)canvas->clip.y+canvas->clip.height;
	if(left<clip_left)left=clip_left;
	if(top<clip_top)top=clip_top;
	if(right>clip_right)right=clip_right;
	if(bottom>clip_bottom)bottom=clip_bottom;
	if(right<=left||bottom<=top)return 0;
	for(y=top;y<bottom;y++){
		gui_canvas_round_row_span(
			y,rect->y,(int64_t)rect->y+rect->height,rect->x,
			(int64_t)rect->x+rect->width,clamped,&start,&end
		);
		gui_canvas_write_round_span(canvas,y,start,end,color);
	}
	clipped=(gui_rect){(int32_t)left,(int32_t)top,
		(uint32_t)(right-left),(uint32_t)(bottom-top)};
	return gui_canvas_mark_damage(canvas,&clipped);
}

int gui_canvas_stroke_round_rect(
	gui_canvas*canvas,const gui_rect*rect,uint32_t radius,uint32_t width,
	gui_color color
){
	uint32_t outer_radius,inner_radius;
	int64_t left,top,right,bottom,x,y,inner_left,inner_top,inner_right,inner_bottom;
	gui_rect clipped,inner;
	int64_t clip_left,clip_top,clip_right,clip_bottom;

	if(!gui_canvas_valid(canvas)||!rect){errno=EINVAL;return -1;}
	if(!width||gui_rect_empty(rect))return 0;
	outer_radius=gui_canvas_clamp_radius(rect,radius);
	if(!outer_radius)return gui_canvas_stroke_rect(canvas,rect,width,color);
	if((uint64_t)width*2>=rect->width||(uint64_t)width*2>=rect->height)
		return gui_canvas_fill_round_rect(canvas,rect,outer_radius,color);
	inner=gui_rect_inset(rect,(int32_t)width);
	inner_radius=outer_radius>width?outer_radius-width:0;
	inner_radius=gui_canvas_clamp_radius(&inner,inner_radius);
	left=rect->x,top=rect->y,right=left+rect->width,bottom=top+rect->height;
	inner_left=inner.x,inner_top=inner.y;
	inner_right=inner_left+inner.width,inner_bottom=inner_top+inner.height;
	clip_left=canvas->clip.x;
	clip_top=canvas->clip.y;
	clip_right=(int64_t)canvas->clip.x+canvas->clip.width;
	clip_bottom=(int64_t)canvas->clip.y+canvas->clip.height;
	if(left<clip_left)left=clip_left;
	if(top<clip_top)top=clip_top;
	if(right>clip_right)right=clip_right;
	if(bottom>clip_bottom)bottom=clip_bottom;
	if(right<=left||bottom<=top)return 0;
	for(y=top;y<bottom;y++)for(x=left;x<right;x++){
		if(!gui_canvas_in_round_rect(
			x,y,rect->x,rect->y,(int64_t)rect->x+rect->width,
			(int64_t)rect->y+rect->height,outer_radius
		))continue;
		if(gui_canvas_in_round_rect(
			x,y,inner_left,inner_top,inner_right,inner_bottom,inner_radius
		))continue;
		gui_canvas_write(canvas,(uint32_t)x,(uint32_t)y,color);
	}
	clipped=(gui_rect){(int32_t)left,(int32_t)top,
		(uint32_t)(right-left),(uint32_t)(bottom-top)};
	return gui_canvas_mark_damage(canvas,&clipped);
}

static int gui_canvas_clip_blit(
	const gui_canvas*destination,gui_point*position,
	const gui_canvas*source,gui_rect*source_rect
){
	gui_rect source_bounds=gui_canvas_bounds(source),clipped;
	int64_t destination_right,destination_bottom,x,y;
	if(!gui_rect_intersect(source_rect,&source_bounds,&clipped))return 0;
	x=(int64_t)position->x+(int64_t)clipped.x-source_rect->x;
	y=(int64_t)position->y+(int64_t)clipped.y-source_rect->y;
	if(x>INT32_MAX||x<INT32_MIN||y>INT32_MAX||y<INT32_MIN)return 0;
	position->x=(int32_t)x,position->y=(int32_t)y;
	*source_rect=clipped;
	if(position->x<0){
		uint32_t skip=(uint32_t)(-(int64_t)position->x);
		if(skip>=source_rect->width)return 0;
		source_rect->x+=(int32_t)skip,source_rect->width-=skip,position->x=0;
	}
	if(position->y<0){
		uint32_t skip=(uint32_t)(-(int64_t)position->y);
		if(skip>=source_rect->height)return 0;
		source_rect->y+=(int32_t)skip,source_rect->height-=skip,position->y=0;
	}
	if(position->x<destination->clip.x){
		uint32_t skip=(uint32_t)((int64_t)destination->clip.x-position->x);
		if(skip>=source_rect->width)return 0;
		source_rect->x+=(int32_t)skip,source_rect->width-=skip,position->x=destination->clip.x;
	}
	if(position->y<destination->clip.y){
		uint32_t skip=(uint32_t)((int64_t)destination->clip.y-position->y);
		if(skip>=source_rect->height)return 0;
		source_rect->y+=(int32_t)skip,source_rect->height-=skip,position->y=destination->clip.y;
	}
	destination_right=(int64_t)position->x+source_rect->width;
	destination_bottom=(int64_t)position->y+source_rect->height;
	if((uint32_t)position->x>=destination->clip.x+destination->clip.width||
		(uint32_t)position->y>=destination->clip.y+destination->clip.height)return 0;
	if(destination_right>(int64_t)destination->clip.x+destination->clip.width)
		source_rect->width=(uint32_t)((int64_t)destination->clip.x+destination->clip.width-position->x);
	if(destination_bottom>(int64_t)destination->clip.y+destination->clip.height)
		source_rect->height=(uint32_t)((int64_t)destination->clip.y+destination->clip.height-position->y);
	return source_rect->width&&source_rect->height?1:0;
}

int gui_canvas_blit(
	gui_canvas*destination,gui_point position,
	const gui_canvas*source,const gui_rect*source_rect
){
	gui_rect selected,damage;
	bool reverse_y=false,reverse_x=false;
	int clipped;
	if(!gui_canvas_valid(destination)||!gui_canvas_valid(source)){errno=EINVAL;return -1;}
	selected=source_rect?*source_rect:gui_canvas_bounds(source);
	if((clipped=gui_canvas_clip_blit(destination,&position,source,&selected))<=0)return clipped;
	if(destination->pixels==source->pixels){
		reverse_y=position.y>selected.y;
		reverse_x=position.y==selected.y&&position.x>selected.x;
	}
	for(uint32_t y=0;y<selected.height;y++){
		uint32_t row=reverse_y?selected.height-1-y:y;
		for(uint32_t x=0;x<selected.width;x++){
			uint32_t column=reverse_x?selected.width-1-x:x;
			gui_color color=gui_canvas_read(source,(uint32_t)selected.x+column,(uint32_t)selected.y+row);
			gui_canvas_write(destination,(uint32_t)position.x+column,(uint32_t)position.y+row,color);
		}
	}
	damage=(gui_rect){position.x,position.y,selected.width,selected.height};
	return gui_canvas_mark_damage(destination,&damage);
}

static unsigned gui_canvas_line_outcode(
	const gui_canvas*canvas,int64_t x,int64_t y
){
	int64_t right=(int64_t)canvas->clip.x+canvas->clip.width;
	int64_t bottom=(int64_t)canvas->clip.y+canvas->clip.height;
	unsigned code=0;
	if(x<canvas->clip.x)code|=1;
	else if(x>=right)code|=2;
	if(y<canvas->clip.y)code|=4;
	else if(y>=bottom)code|=8;
	return code;
}

static int64_t gui_canvas_line_ratio(int64_t value,int64_t numerator,int64_t denominator){
	bool negative=(value<0)^(numerator<0)^(denominator<0);
	uint64_t left=(uint64_t)(value<0?-value:value);
	uint64_t right=(uint64_t)(numerator<0?-numerator:numerator);
	uint64_t divisor=(uint64_t)(denominator<0?-denominator:denominator);
	uint64_t result=left*right/divisor;
	return negative?-(int64_t)result:(int64_t)result;
}

static bool gui_canvas_clip_line(
	const gui_canvas*canvas,int64_t*x0,int64_t*y0,int64_t*x1,int64_t*y1
){
	if(gui_rect_empty(&canvas->clip))return false;
	for(;;){
		unsigned first=gui_canvas_line_outcode(canvas,*x0,*y0);
		unsigned second=gui_canvas_line_outcode(canvas,*x1,*y1);
		unsigned outside;
		int64_t x,y;
		if(!(first|second))return true;
		if(first&second)return false;
		outside=first?:second;
		if(outside&8){
			y=(int64_t)canvas->clip.y+canvas->clip.height-1;
			x=*x0+gui_canvas_line_ratio(*x1-*x0,y-*y0,*y1-*y0);
		}else if(outside&4){
			y=canvas->clip.y;
			x=*x0+gui_canvas_line_ratio(*x1-*x0,y-*y0,*y1-*y0);
		}else if(outside&2){
			x=(int64_t)canvas->clip.x+canvas->clip.width-1;
			y=*y0+gui_canvas_line_ratio(*y1-*y0,x-*x0,*x1-*x0);
		}else{
			x=canvas->clip.x;
			y=*y0+gui_canvas_line_ratio(*y1-*y0,x-*x0,*x1-*x0);
		}
		if(outside==first)*x0=x,*y0=y;
		else *x1=x,*y1=y;
	}
}

int gui_canvas_draw_line(
	gui_canvas*canvas,gui_point first,gui_point second,gui_color color
){
	int64_t x=first.x,y=first.y,end_x=second.x,end_y=second.y;
	int64_t dx,dy,step_x,step_y,error;
	int64_t left,top,right,bottom;
	gui_rect damage;
	if(!gui_canvas_valid(canvas)){errno=EINVAL;return -1;}
	if(!gui_canvas_clip_line(canvas,&x,&y,&end_x,&end_y))return 0;
	left=x<end_x?x:end_x,top=y<end_y?y:end_y;
	right=x>end_x?x:end_x,bottom=y>end_y?y:end_y;
	dx=x<end_x?end_x-x:x-end_x,dy=y<end_y?y-end_y:end_y-y;
	step_x=x<end_x?1:-1,step_y=y<end_y?1:-1,error=dx+dy;
	for(;;){
		gui_canvas_write(canvas,(uint32_t)x,(uint32_t)y,color);
		if(x==end_x&&y==end_y)break;
		int64_t doubled=error*2;
		if(doubled>=dy)error+=dy,x+=step_x;
		if(doubled<=dx)error+=dx,y+=step_y;
	}
	damage=(gui_rect){(int32_t)left,(int32_t)top,
		(uint32_t)(right-left+1),(uint32_t)(bottom-top+1)};
	return gui_canvas_mark_damage(canvas,&damage);
}
