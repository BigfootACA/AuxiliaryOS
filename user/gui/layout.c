/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/layout.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>

static uint32_t gui_layout_min(uint32_t preferred,uint32_t minimum){
	return preferred<minimum?minimum:preferred;
}

static uint32_t gui_layout_max(uint32_t preferred,uint32_t maximum){
	if(!maximum)return preferred;
	return preferred>maximum?maximum:preferred;
}

static uint32_t gui_layout_axis_min(const gui_layout_item*item,bool row){
	return row?item->minimum.width:item->minimum.height;
}

static uint32_t gui_layout_axis_preferred(const gui_layout_item*item,bool row){
	return row?item->preferred.width:item->preferred.height;
}

static uint32_t gui_layout_axis_max(const gui_layout_item*item,bool row){
	return row?item->maximum.width:item->maximum.height;
}

static uint32_t gui_layout_cross_min(const gui_layout_item*item,bool row){
	return row?item->minimum.height:item->minimum.width;
}

static uint32_t gui_layout_cross_preferred(const gui_layout_item*item,bool row){
	return row?item->preferred.height:item->preferred.width;
}

static uint32_t gui_layout_cross_max(const gui_layout_item*item,bool row){
	return row?item->maximum.height:item->maximum.width;
}

static uint64_t gui_layout_total(
	const gui_layout_item*items,const uint32_t*lengths,size_t count
){
	uint64_t total=0;
	for(size_t index=0;index<count;index++)if(items[index].visible)total+=lengths[index];
	return total;
}

static void gui_layout_grow(
	gui_layout_item*items,uint32_t*lengths,size_t count,bool row,uint64_t extra
){
	while(extra){
		uint64_t weight=0,moved=0,round=extra;
		for(size_t index=0;index<count;index++){
			uint32_t maximum=gui_layout_axis_max(&items[index],row);
			if(items[index].visible&&items[index].flex&&(!maximum||lengths[index]<maximum))
				weight+=items[index].flex;
		}
		if(!weight)break;
		for(size_t index=0;index<count&&extra;index++){
			uint32_t maximum=gui_layout_axis_max(&items[index],row);
			uint64_t add,capacity=maximum?(uint64_t)maximum-lengths[index]:UINT32_MAX-lengths[index];
			if(!items[index].visible||!items[index].flex||!capacity)continue;
			add=round*items[index].flex/weight;
			if(!add)add=1;
			if(add>capacity)add=capacity;
			if(add>extra)add=extra;
			lengths[index]+=(uint32_t)add,extra-=add,moved+=add;
		}
		if(!moved)break;
	}
}

static void gui_layout_shrink(
	gui_layout_item*items,uint32_t*lengths,size_t count,bool row,uint64_t excess
){
	while(excess){
		uint64_t capacity=0,moved=0,round=excess;
		for(size_t index=0;index<count;index++)if(items[index].visible)
			capacity+=(uint64_t)lengths[index]-gui_layout_axis_min(&items[index],row);
		if(!capacity)break;
		for(size_t index=0;index<count&&excess;index++){
			uint64_t available,cut;
			if(!items[index].visible)continue;
			available=(uint64_t)lengths[index]-gui_layout_axis_min(&items[index],row);
			if(!available)continue;
			cut=round*available/capacity;
			if(!cut)cut=1;
			if(cut>available)cut=available;
			if(cut>excess)cut=excess;
			lengths[index]-=(uint32_t)cut,excess-=cut,moved+=cut;
		}
		if(!moved)break;
	}
}

int gui_layout_flex(
	const gui_rect*container,gui_layout_item*items,size_t count,
	gui_layout_direction direction,uint32_t gap,
	gui_layout_justify justify,gui_layout_align align
){
	bool row;
	size_t visible=0;
	uint64_t base_total=0,gaps=0;
	uint32_t axis,cross;
	uint32_t*lengths;
	if(!container||(!items&&count)||direction>GUI_LAYOUT_COLUMN||
		justify>GUI_LAYOUT_SPACE_AROUND||align>GUI_LAYOUT_ALIGN_STRETCH){
		errno=EINVAL;
		return -1;
	}
	row=direction==GUI_LAYOUT_ROW;
	axis=row?container->width:container->height;
	cross=row?container->height:container->width;
	if(count){
		lengths=calloc(count,sizeof(*lengths));
		if(!lengths){errno=ENOMEM;return -1;}
	}else lengths=NULL;
	for(size_t index=0;index<count;index++){
		gui_layout_item*item=&items[index];
		uint32_t minimum,preferred,maximum;
		item->frame=(gui_rect){0,0,0,0};
		if(!item->visible)continue;
		visible++;
		minimum=gui_layout_axis_min(item,row);
		preferred=gui_layout_axis_preferred(item,row);
		maximum=gui_layout_axis_max(item,row);
		if(maximum&&maximum<minimum){free(lengths);errno=EINVAL;return -1;}
		if(gui_layout_cross_max(item,row)&&gui_layout_cross_max(item,row)<gui_layout_cross_min(item,row)){
			free(lengths);errno=EINVAL;return -1;
		}
		preferred=gui_layout_min(preferred,minimum);
		preferred=gui_layout_max(preferred,maximum);
		lengths[index]=preferred;
		base_total+=preferred;
	}
	if(!visible){free(lengths);return 0;}
	if(visible>1){
		if(gap&&(uint64_t)(visible-1)>UINT64_MAX/gap){
			free(lengths);errno=EOVERFLOW;return -1;
		}
		gaps=(uint64_t)(visible-1)*gap;
	}
	if(gaps>(uint64_t)axis||base_total>(uint64_t)axis-gaps){
		uint64_t available=gaps>(uint64_t)axis?0:(uint64_t)axis-gaps;
		uint64_t excess=base_total-available;
		gui_layout_shrink(items,lengths,count,row,excess);
		base_total=gui_layout_total(items,lengths,count);
	}else if(base_total<(uint64_t)axis-gaps){
		uint64_t extra=(uint64_t)axis-gaps-base_total;
		gui_layout_grow(items,lengths,count,row,extra);
		base_total=gui_layout_total(items,lengths,count);
	}
	{
		uint64_t used=0,remaining=axis;
		uint64_t leading=0,between=gap;
		size_t placed=0;
		if(gaps<=(uint64_t)axis&&base_total<=(uint64_t)axis-gaps){
			remaining=(uint64_t)axis-gaps-base_total;
			switch(justify){
			case GUI_LAYOUT_CENTER:leading=(uint32_t)(remaining/2);break;
			case GUI_LAYOUT_END:leading=(uint32_t)remaining;break;
			case GUI_LAYOUT_SPACE_BETWEEN:
				if(visible>1)between=gap+remaining/(visible-1);
				break;
			case GUI_LAYOUT_SPACE_AROUND:
				between=gap+remaining/visible;leading=(remaining/visible)/2;break;
			default:break;
			}
		}
		for(size_t index=0;index<count;index++){
			gui_layout_item*item=&items[index];
			uint32_t cross_size,cross_min,cross_max;
			int32_t cross_position;
			int64_t main_coordinate,cross_coordinate;
			if(!item->visible)continue;
			cross_min=gui_layout_cross_min(item,row);
			cross_size=gui_layout_cross_preferred(item,row);
			cross_max=gui_layout_cross_max(item,row);
			cross_size=gui_layout_min(cross_size,cross_min);
			cross_size=gui_layout_max(cross_size,cross_max);
			if(align==GUI_LAYOUT_ALIGN_STRETCH){
				cross_size=cross;
				if(cross_max&&cross_size>cross_max)cross_size=cross_max;
				if(cross_size<cross_min)cross_size=cross_min;
			}
			if(cross_size>cross)cross_size=cross;
			switch(align){
			case GUI_LAYOUT_ALIGN_CENTER:cross_position=(int32_t)((cross-cross_size)/2);break;
			case GUI_LAYOUT_ALIGN_END:cross_position=(int32_t)(cross-cross_size);break;
			default:cross_position=0;break;
			}
			main_coordinate=(int64_t)(row?container->x:container->y)+leading+used;
			cross_coordinate=(int64_t)(row?container->y:container->x)+cross_position;
			if(main_coordinate>INT32_MAX||main_coordinate<INT32_MIN||
				cross_coordinate>INT32_MAX||cross_coordinate<INT32_MIN){
				free(lengths);errno=EOVERFLOW;return -1;
			}
			if(row)item->frame=(gui_rect){
				(int32_t)main_coordinate,(int32_t)cross_coordinate,lengths[index],cross_size
			};
			else item->frame=(gui_rect){
				(int32_t)cross_coordinate,(int32_t)main_coordinate,cross_size,lengths[index]
			};
			used+=lengths[index];
			if(++placed<visible)used+=between;
		}
	}
	free(lengths);
	return 0;
}
