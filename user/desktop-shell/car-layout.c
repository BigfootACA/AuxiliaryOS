/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"car-layout.h"
#include<gui/shell-prefs.h>
#include<limits.h>

#define DESKTOP_SHELL_CAR_EDGE 24U
#define DESKTOP_SHELL_CAR_TILE_WIDTH 220U
#define DESKTOP_SHELL_CAR_TILE_HEIGHT 132U
#define DESKTOP_SHELL_CAR_MAX_COLUMNS 4U
#define DESKTOP_SHELL_CAR_MAX_ROWS 3U

desktop_shell_car_layout desktop_shell_car_layout_make(
	uint32_t width,uint32_t height,size_t count,uint32_t dpi,size_t requested_page
){
	desktop_shell_car_layout layout={0};
	uint32_t edge,tile_width,tile_height,available_width,available_height;
	if(!width||!height||!dpi)return layout;
	edge=shell_prefs_scale(DESKTOP_SHELL_CAR_EDGE,dpi);
	tile_width=shell_prefs_scale(DESKTOP_SHELL_CAR_TILE_WIDTH,dpi);
	tile_height=shell_prefs_scale(DESKTOP_SHELL_CAR_TILE_HEIGHT,dpi);
	available_width=width>edge*2U?width-edge*2U:width;
	available_height=height>edge*2U?height-edge*2U:height;
	layout.columns=available_width/tile_width;
	if(!layout.columns)layout.columns=1;
	if(layout.columns>DESKTOP_SHELL_CAR_MAX_COLUMNS)
		layout.columns=DESKTOP_SHELL_CAR_MAX_COLUMNS;
	layout.rows=available_height/tile_height;
	if(!layout.rows)layout.rows=1;
	if(layout.rows>DESKTOP_SHELL_CAR_MAX_ROWS)
		layout.rows=DESKTOP_SHELL_CAR_MAX_ROWS;
	layout.cell_width=available_width/layout.columns;
	layout.cell_height=available_height/layout.rows;
	if(!layout.columns||!layout.rows||
		(size_t)layout.columns>SIZE_MAX/layout.rows)return (desktop_shell_car_layout){0};
	layout.capacity=(size_t)layout.columns*layout.rows;
	layout.page_count=count/layout.capacity+(count%layout.capacity!=0);
	if(!count)layout.page_count=1;
	layout.page=requested_page<layout.page_count?requested_page:layout.page_count-1U;
	if(layout.page>SIZE_MAX/layout.capacity)return (desktop_shell_car_layout){0};
	layout.first=layout.page*layout.capacity;
	layout.shown=count-layout.first<layout.capacity?count-layout.first:layout.capacity;
	return layout;
}
