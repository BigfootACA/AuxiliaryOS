/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/geometry.h>
#include<limits.h>

static int32_t gui_coordinate(int64_t value){
	if(value>INT32_MAX)return INT32_MAX;
	if(value<INT32_MIN)return INT32_MIN;
	return (int32_t)value;
}

static uint32_t gui_extent(int64_t value){
	if(value<=0)return 0;
	if((uint64_t)value>UINT32_MAX)return UINT32_MAX;
	return (uint32_t)value;
}

gui_rect gui_rect_make(int32_t x,int32_t y,uint32_t width,uint32_t height){
	return (gui_rect){x,y,width,height};
}

bool gui_rect_empty(const gui_rect*rect){
	return !rect||!rect->width||!rect->height;
}

bool gui_rect_contains(const gui_rect*rect,gui_point point){
	int64_t right,bottom;
	if(gui_rect_empty(rect))return false;
	right=(int64_t)rect->x+rect->width;
	bottom=(int64_t)rect->y+rect->height;
	return (int64_t)point.x>=rect->x&&(int64_t)point.x<right&&
		(int64_t)point.y>=rect->y&&(int64_t)point.y<bottom;
}

bool gui_rect_intersect(const gui_rect*first,const gui_rect*second,gui_rect*result){
	int64_t left,top,right,bottom;
	if(!first||!second||!result)return false;
	if(gui_rect_empty(first)||gui_rect_empty(second)){
		*result=(gui_rect){0,0,0,0};
		return false;
	}
	left=(int64_t)first->x>(int64_t)second->x?first->x:second->x;
	top=(int64_t)first->y>(int64_t)second->y?first->y:second->y;
	right=(int64_t)first->x+first->width<(int64_t)second->x+second->width?
		(int64_t)first->x+first->width:(int64_t)second->x+second->width;
	bottom=(int64_t)first->y+first->height<(int64_t)second->y+second->height?
		(int64_t)first->y+first->height:(int64_t)second->y+second->height;
	if(right<=left||bottom<=top){
		*result=(gui_rect){gui_coordinate(left),gui_coordinate(top),0,0};
		return false;
	}
	*result=(gui_rect){
		gui_coordinate(left),gui_coordinate(top),
		gui_extent(right-left),gui_extent(bottom-top)
	};
	return true;
}

gui_rect gui_rect_union(const gui_rect*first,const gui_rect*second){
	int64_t left,top,right,bottom;
	if(!first||gui_rect_empty(first))return second?*second:(gui_rect){0,0,0,0};
	if(!second||gui_rect_empty(second))return *first;
	left=(int64_t)first->x<(int64_t)second->x?first->x:second->x;
	top=(int64_t)first->y<(int64_t)second->y?first->y:second->y;
	right=(int64_t)first->x+first->width>(int64_t)second->x+second->width?
		(int64_t)first->x+first->width:(int64_t)second->x+second->width;
	bottom=(int64_t)first->y+first->height>(int64_t)second->y+second->height?
		(int64_t)first->y+first->height:(int64_t)second->y+second->height;
	return (gui_rect){
		gui_coordinate(left),gui_coordinate(top),
		gui_extent(right-left),gui_extent(bottom-top)
	};
}

gui_rect gui_rect_translate(const gui_rect*rect,int32_t x,int32_t y){
	if(!rect)return (gui_rect){0,0,0,0};
	return (gui_rect){gui_coordinate((int64_t)rect->x+x),
		gui_coordinate((int64_t)rect->y+y),rect->width,rect->height};
}

gui_rect gui_rect_inset(const gui_rect*rect,uint32_t amount){
	uint64_t twice=(uint64_t)amount*2;
	if(!rect)return (gui_rect){0,0,0,0};
	if(twice>=(uint64_t)rect->width||twice>=(uint64_t)rect->height){
		return (gui_rect){gui_coordinate((int64_t)rect->x+rect->width/2),
			gui_coordinate((int64_t)rect->y+rect->height/2),0,0};
	}
	return (gui_rect){gui_coordinate((int64_t)rect->x+amount),
		gui_coordinate((int64_t)rect->y+amount),
		rect->width-(uint32_t)twice,rect->height-(uint32_t)twice};
}

gui_rect gui_rect_clamp(const gui_rect*rect,const gui_rect*bounds){
	gui_rect result;
	if(!gui_rect_intersect(rect,bounds,&result))return (gui_rect){0,0,0,0};
	return result;
}
