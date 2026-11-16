/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/tablet-shell.h>
#include<errno.h>
#include<limits.h>
#include<sys/param.h>

int gui_tablet_split_layout_make(
	const gui_rect*workspace,uint32_t divider_width,uint32_t ratio,
	uint32_t minimum_left_width,uint32_t minimum_right_width,
	gui_tablet_split_layout*layout
){
	uint64_t available,left_width;
	if(!workspace||!layout||!workspace->width||!workspace->height||
		divider_width>=workspace->width||
		ratio>GUI_TABLET_SPLIT_RATIO_SCALE){errno=EINVAL;return -1;}
	available=(uint64_t)workspace->width-divider_width;
	left_width=available*ratio/GUI_TABLET_SPLIT_RATIO_SCALE;
	if(left_width<minimum_left_width||available-left_width<minimum_right_width){
		errno=ENOSPC;
		return -1;
	}
	*layout=(gui_tablet_split_layout){
		.left={
			.x=workspace->x,
			.y=workspace->y,
			.width=(uint32_t)left_width,
			.height=workspace->height,
		},
		.divider={
			.x=workspace->x+(int32_t)left_width,
			.y=workspace->y,
			.width=divider_width,
			.height=workspace->height,
		},
		.right={
			.x=workspace->x+(int32_t)left_width+(int32_t)divider_width,
			.y=workspace->y,
			.width=(uint32_t)(available-left_width),
			.height=workspace->height,
		},
	};
	return 0;
}

int gui_tablet_split_ratio_at(
	const gui_rect*workspace,uint32_t divider_width,int64_t x,
	uint32_t minimum_left_width,uint32_t minimum_right_width,
	uint32_t*ratio
){
	uint64_t available,minimum,maximum,position;
	if(!workspace||!ratio||!workspace->width||divider_width>=workspace->width){
		errno=EINVAL;
		return -1;
	}
	available=(uint64_t)workspace->width-divider_width;
	if((uint64_t)minimum_left_width+minimum_right_width>available){
		errno=ENOSPC;
		return -1;
	}
	position=x<(int64_t)workspace->x?0:(uint64_t)(x-workspace->x);
	if(position>available)position=available;
	minimum=((uint64_t)minimum_left_width*GUI_TABLET_SPLIT_RATIO_SCALE+available-1U)/available;
	maximum=GUI_TABLET_SPLIT_RATIO_SCALE-
		((uint64_t)minimum_right_width*GUI_TABLET_SPLIT_RATIO_SCALE+available-1U)/available;
	position=(position*GUI_TABLET_SPLIT_RATIO_SCALE+available/2U)/available;
	if(position<minimum)position=minimum;
	if(position>maximum)position=maximum;
	*ratio=(uint32_t)position;
	return 0;
}

int gui_tablet_float_layout_make(
	const gui_rect*workspace,uint32_t cascade,uint32_t minimum_width,
	uint32_t minimum_height,gui_tablet_float_layout*layout
){
	uint32_t width,height,inset,step,x,y;
	if(!workspace||!layout||!workspace->width||!workspace->height){
		errno=EINVAL;
		return -1;
	}
	if(minimum_width>workspace->width||minimum_height>workspace->height){
		errno=ENOSPC;
		return -1;
	}
	width=MIN(workspace->width,(uint32_t)((uint64_t)workspace->width*2U/3U));
	height=MIN(workspace->height,(uint32_t)((uint64_t)workspace->height*3U/4U));
	if(width<minimum_width)width=minimum_width;
	if(height<minimum_height)height=minimum_height;
	step=MIN(workspace->width/32U,32U);
	inset=(uint32_t)(((uint64_t)step*cascade)%(step*4U+1U));
	x=workspace->x+(workspace->width-width)/2U+inset;
	y=workspace->y+(workspace->height-height)/2U+inset;
	if(x+(int32_t)width>workspace->x+workspace->width){
		x=workspace->x+workspace->width-width;
	}else if(x<workspace->x)x=workspace->x;
	if(y+(int32_t)height>workspace->y+workspace->height){
		y=workspace->y+workspace->height-height;
	}else if(y<workspace->y)y=workspace->y;
	*layout=(gui_tablet_float_layout){
		.bounds={.x=x,.y=y,.width=width,.height=height},
		.inset=inset,
	};
	return 0;
}
