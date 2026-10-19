/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"desktop-shortcuts.h"
#include<stdbool.h>
#include<gui/shell-prefs.h>

/* Sizes at SHELL_PREFS_DPI_DEFAULT, scaled to the process ui dpi. */
#define DESKTOP_SHORTCUT_PADDING shell_prefs_px(16U)
#define DESKTOP_SHORTCUT_TILE_WIDTH shell_prefs_px(96U)
#define DESKTOP_SHORTCUT_TILE_HEIGHT shell_prefs_px(92U)
#define DESKTOP_SHORTCUT_GAP shell_prefs_px(12U)
#define DESKTOP_SHORTCUT_DOCK_TILE_WIDTH shell_prefs_px(88U)
#define DESKTOP_SHORTCUT_DOCK_TILE_HEIGHT shell_prefs_px(74U)
#define DESKTOP_SHORTCUT_DOCK_GAP shell_prefs_px(8U)
#define DESKTOP_SHORTCUT_DOCK_BOTTOM_GAP shell_prefs_px(20U)
#define DESKTOP_SHORTCUT_DOCK_WORKAREA_TOP_GAP shell_prefs_px(10U)
#define DESKTOP_SHORTCUT_FOOTER_GAP shell_prefs_px(8U)
#define DESKTOP_SHORTCUT_FOOTER_HEIGHT shell_prefs_px(32U)
#define DESKTOP_SHORTCUT_CONTROL_WIDTH shell_prefs_px(40U)
#define DESKTOP_SHORTCUT_INDICATOR_WIDTH shell_prefs_px(96U)

static uint32_t desktop_shortcut_min(uint32_t first,uint32_t second){
	return first<second?first:second;
}

static uint32_t desktop_shortcut_capacity(
	uint32_t extent,uint32_t tile,uint32_t gap
){
	uint64_t slots;
	if(!extent)return 1;
	if(!tile)tile=1;
	slots=((uint64_t)extent+gap)/((uint64_t)tile+gap);
	if(!slots)return 1;
	return slots>UINT32_MAX?UINT32_MAX:(uint32_t)slots;
}

static size_t desktop_shortcut_page_capacity(uint32_t columns,uint32_t rows){
	size_t maximum=(size_t)-1;
	if((size_t)rows>maximum/(size_t)columns)return maximum;
	return (size_t)columns*(size_t)rows;
}

static bool desktop_shortcut_rect_hit(
	const desktop_shell_shortcut_rect*rect,int32_t x,int32_t y
){
	return rect&&rect->width&&rect->height&&x>=rect->x&&y>=rect->y&&
		(int64_t)x<(int64_t)rect->x+rect->width&&
		(int64_t)y<(int64_t)rect->y+rect->height;
}

desktop_shell_shortcut_layout desktop_shell_shortcut_layout_make(
	int32_t x,int32_t y,uint32_t width,uint32_t height,
	size_t count,size_t requested_page
){
	desktop_shell_shortcut_layout layout={.workspace={x,y,width,height}};
	uint32_t padding_x=desktop_shortcut_min(DESKTOP_SHORTCUT_PADDING,width/2U);
	uint32_t padding_y=desktop_shortcut_min(DESKTOP_SHORTCUT_PADDING,height/2U);
	uint32_t inner_width=width-padding_x*2U;
	uint32_t inner_height=height-padding_y*2U;
	uint32_t grid_height=inner_height;
	uint32_t footer_height=0;
	size_t capacity;
	if(!width||!height){
		layout.page=desktop_shell_launcher_page_make(count,1,requested_page);
		return layout;
	}
	layout.grid_x=x+(int32_t)padding_x;
	layout.grid_y=y+(int32_t)padding_y;
	layout.tile_width=desktop_shortcut_min(DESKTOP_SHORTCUT_TILE_WIDTH,inner_width);
	layout.tile_height=desktop_shortcut_min(DESKTOP_SHORTCUT_TILE_HEIGHT,inner_height);
	if(!layout.tile_width)layout.tile_width=1;
	if(!layout.tile_height)layout.tile_height=1;
	layout.horizontal_gap=DESKTOP_SHORTCUT_GAP;
	layout.vertical_gap=DESKTOP_SHORTCUT_GAP;
	/* A normal desktop has a small, stable app set. Keep it as a bottom dock
	 * instead of spending most of the workspace on a sparse column grid. */
	if(count&&count<=12U&&inner_width>=DESKTOP_SHORTCUT_DOCK_TILE_WIDTH&&
		inner_height>=DESKTOP_SHORTCUT_DOCK_TILE_HEIGHT&&
		count<=desktop_shortcut_capacity(
			inner_width,DESKTOP_SHORTCUT_DOCK_TILE_WIDTH,
			DESKTOP_SHORTCUT_DOCK_GAP
		)){
		uint32_t dock_width;
		layout.tile_width=DESKTOP_SHORTCUT_DOCK_TILE_WIDTH;
		layout.tile_height=DESKTOP_SHORTCUT_DOCK_TILE_HEIGHT;
		layout.horizontal_gap=DESKTOP_SHORTCUT_DOCK_GAP;
		layout.vertical_gap=DESKTOP_SHORTCUT_DOCK_GAP;
		layout.columns=(uint32_t)count;
		layout.rows=1U;
		layout.compact=true;
		dock_width=layout.columns*layout.tile_width+
			(layout.columns-1U)*layout.horizontal_gap;
		layout.grid_x=x+(int32_t)((width-dock_width)/2U);
		{
			uint32_t bottom_gap=desktop_shortcut_min(
				DESKTOP_SHORTCUT_DOCK_BOTTOM_GAP,
				height>layout.tile_height?height-layout.tile_height:0U
			);
			layout.grid_y=y+(int32_t)(height-bottom_gap-layout.tile_height);
		}
		layout.page=desktop_shell_launcher_page_make(
			count,count,requested_page
		);
		return layout;
	}
	layout.columns=desktop_shortcut_capacity(
		inner_width,layout.tile_width,layout.horizontal_gap
	);
	layout.rows=desktop_shortcut_capacity(
		inner_height,layout.tile_height,layout.vertical_gap
	);
	capacity=desktop_shortcut_page_capacity(layout.columns,layout.rows);
	layout.page=desktop_shell_launcher_page_make(count,capacity,requested_page);
	if(layout.page.paged&&inner_height){
		footer_height=desktop_shortcut_min(
			DESKTOP_SHORTCUT_FOOTER_HEIGHT,inner_height/3U
		);
		if(footer_height&&inner_height>footer_height+DESKTOP_SHORTCUT_FOOTER_GAP)
			grid_height=inner_height-footer_height-DESKTOP_SHORTCUT_FOOTER_GAP;
		layout.tile_height=desktop_shortcut_min(DESKTOP_SHORTCUT_TILE_HEIGHT,grid_height);
		if(!layout.tile_height)layout.tile_height=1;
		layout.rows=desktop_shortcut_capacity(
			grid_height,layout.tile_height,layout.vertical_gap
		);
		capacity=desktop_shortcut_page_capacity(layout.columns,layout.rows);
		layout.page=desktop_shell_launcher_page_make(count,capacity,requested_page);
	}
	if(layout.page.paged&&footer_height&&inner_width){
		uint32_t footer_width=DESKTOP_SHORTCUT_CONTROL_WIDTH*2U+
			DESKTOP_SHORTCUT_INDICATOR_WIDTH;
		uint32_t control_width,footer_x;
		if(footer_width>inner_width)footer_width=inner_width;
		control_width=desktop_shortcut_min(
			DESKTOP_SHORTCUT_CONTROL_WIDTH,footer_width/3U
		);
		footer_x=(inner_width-footer_width)/2U;
		layout.previous=(desktop_shell_shortcut_rect){
			layout.grid_x+(int32_t)footer_x,
			layout.grid_y+(int32_t)(grid_height+DESKTOP_SHORTCUT_FOOTER_GAP),
			control_width,footer_height,
		};
		layout.indicator=(desktop_shell_shortcut_rect){
			layout.previous.x+(int32_t)control_width,layout.previous.y,
			footer_width-control_width*2U,footer_height,
		};
		layout.next=(desktop_shell_shortcut_rect){
			layout.indicator.x+(int32_t)layout.indicator.width,layout.previous.y,
			control_width,footer_height,
		};
	}
	return layout;
}

uint32_t desktop_shell_shortcut_workarea_bottom(
	const desktop_shell_shortcut_layout*layout,uint32_t output_height
){
	int64_t top;
	if(!layout||!layout->compact||!layout->page.shown)return 0;
	top=(int64_t)layout->grid_y-DESKTOP_SHORTCUT_DOCK_WORKAREA_TOP_GAP;
	if(top<=0)return output_height;
	if((uint64_t)top>=output_height)return 0;
	return output_height-(uint32_t)top;
}

desktop_shell_shortcut_rect desktop_shell_shortcut_layout_rect(
	const desktop_shell_shortcut_layout*layout,size_t index
){
	desktop_shell_shortcut_rect rect={0};
	size_t slot,column,row;
	if(!layout||!layout->tile_width||!layout->tile_height||
		index<layout->page.first||
		index-layout->page.first>=layout->page.shown||!layout->rows)return rect;
	slot=index-layout->page.first;
	column=slot/layout->rows;
	row=slot%layout->rows;
	if(column>=layout->columns)return rect;
	rect=(desktop_shell_shortcut_rect){
		layout->grid_x+(int32_t)(column*(layout->tile_width+layout->horizontal_gap)),
		layout->grid_y+(int32_t)(row*(layout->tile_height+layout->vertical_gap)),
		layout->tile_width,layout->tile_height,
	};
	return rect;
}

desktop_shell_shortcut_hit desktop_shell_shortcut_layout_hit(
	const desktop_shell_shortcut_layout*layout,int32_t x,int32_t y
){
	desktop_shell_shortcut_hit none={
		.kind=DESKTOP_SHELL_SHORTCUT_HIT_NONE,
		.index=DESKTOP_SHELL_SHORTCUT_NO_INDEX,
	};
	uint32_t dx,dy,column,row;
	size_t slot;
	if(!layout)return none;
	if(desktop_shortcut_rect_hit(&layout->previous,x,y))
		return (desktop_shell_shortcut_hit){DESKTOP_SHELL_SHORTCUT_HIT_PREVIOUS,0};
	if(desktop_shortcut_rect_hit(&layout->next,x,y))
		return (desktop_shell_shortcut_hit){DESKTOP_SHELL_SHORTCUT_HIT_NEXT,0};
	if(x<layout->grid_x||y<layout->grid_y||!layout->tile_width||
		!layout->tile_height||!layout->rows||!layout->columns)return none;
	dx=(uint32_t)(x-layout->grid_x);
	dy=(uint32_t)(y-layout->grid_y);
	column=dx/(layout->tile_width+layout->horizontal_gap);
	row=dy/(layout->tile_height+layout->vertical_gap);
	if(column>=layout->columns||row>=layout->rows||
		dx%(layout->tile_width+layout->horizontal_gap)>=layout->tile_width||
		dy%(layout->tile_height+layout->vertical_gap)>=layout->tile_height)return none;
	if((size_t)column>(size_t)-1/layout->rows)return none;
	slot=(size_t)column*layout->rows+row;
	if(slot>=layout->page.shown)return none;
	return (desktop_shell_shortcut_hit){
		DESKTOP_SHELL_SHORTCUT_HIT_APPLICATION,layout->page.first+slot
	};
}
