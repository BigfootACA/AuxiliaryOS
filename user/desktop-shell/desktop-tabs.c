/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"desktop-tabs.h"
#include<gui/shell-prefs.h>

/* Sizes at SHELL_PREFS_DPI_DEFAULT, scaled to the process ui dpi. */
#define DESKTOP_SHELL_TAB_START_X shell_prefs_px(88U)
#define DESKTOP_SHELL_TAB_RIGHT_RESERVE_COMPACT shell_prefs_px(80U)
#define DESKTOP_SHELL_TAB_RIGHT_RESERVE_SESSION shell_prefs_px(144U)
#define DESKTOP_SHELL_TAB_SESSION_MIN_WIDTH shell_prefs_px(480U)
#define DESKTOP_SHELL_TAB_WIDTH shell_prefs_px(32U)
#define DESKTOP_SHELL_TAB_STRIDE shell_prefs_px(36U)
#define DESKTOP_SHELL_TAB_PAGE_WIDTH shell_prefs_px(24U)
#define DESKTOP_SHELL_TAB_PAGE_GAP shell_prefs_px(4U)
#define DESKTOP_SHELL_TAB_MAX_VISIBLE 8U

desktop_shell_tab_layout desktop_shell_tab_layout_make(
	uint32_t width,size_t count,size_t requested_page
){
	uint32_t right_reserve=width>=DESKTOP_SHELL_TAB_SESSION_MIN_WIDTH?
		DESKTOP_SHELL_TAB_RIGHT_RESERVE_SESSION:
		DESKTOP_SHELL_TAB_RIGHT_RESERVE_COMPACT;
	desktop_shell_tab_layout layout={
		.x=DESKTOP_SHELL_TAB_START_X,
		.end_x=DESKTOP_SHELL_TAB_START_X,
		.stride=DESKTOP_SHELL_TAB_STRIDE,
		.item_width=DESKTOP_SHELL_TAB_WIDTH,
		.page_width=DESKTOP_SHELL_TAB_PAGE_WIDTH,
		.right_reserve=right_reserve,
	};
	uint32_t available,reserve;
	size_t capacity;
	if(!count||width<=DESKTOP_SHELL_TAB_START_X+right_reserve)
		return layout;
	available=width-DESKTOP_SHELL_TAB_START_X-right_reserve;
	capacity=available/DESKTOP_SHELL_TAB_STRIDE;
	if(capacity>DESKTOP_SHELL_TAB_MAX_VISIBLE)capacity=DESKTOP_SHELL_TAB_MAX_VISIBLE;
	if(!capacity)return layout;
	if(count<capacity)capacity=count;
	if(count>capacity){
		reserve=DESKTOP_SHELL_TAB_PAGE_WIDTH*2U+DESKTOP_SHELL_TAB_PAGE_GAP*2U;
		if(available<=reserve)return layout;
		capacity=(available-reserve)/DESKTOP_SHELL_TAB_STRIDE;
		if(capacity>DESKTOP_SHELL_TAB_MAX_VISIBLE)capacity=DESKTOP_SHELL_TAB_MAX_VISIBLE;
		if(!capacity)return layout;
		layout.paged=true;
		layout.previous_x=layout.x+(int32_t)(capacity*DESKTOP_SHELL_TAB_STRIDE);
		layout.next_x=layout.previous_x+(int32_t)(DESKTOP_SHELL_TAB_PAGE_WIDTH+DESKTOP_SHELL_TAB_PAGE_GAP);
		layout.end_x=layout.next_x+(int32_t)(DESKTOP_SHELL_TAB_PAGE_WIDTH+DESKTOP_SHELL_TAB_PAGE_GAP);
	}
	layout.capacity=capacity;
	layout.page_count=count/capacity+(count%capacity!=0);
	layout.page=requested_page<layout.page_count?requested_page:layout.page_count-1U;
	layout.first=layout.page*capacity;
	layout.shown=count-layout.first<capacity?count-layout.first:capacity;
	if(!layout.paged)layout.end_x=layout.x+(int32_t)(layout.shown*DESKTOP_SHELL_TAB_STRIDE);
	return layout;
}

desktop_shell_tab_hit desktop_shell_tab_layout_hit(
	const desktop_shell_tab_layout*layout,int32_t x,int32_t y
){
	desktop_shell_tab_hit hit={0};
	int32_t top;
	if(!layout)return hit;
	top=(int32_t)shell_prefs_px(6U);
	if(y<top||y>=top+(int32_t)shell_prefs_px(28U))return hit;
	if(x>=layout->x&&layout->stride){
		size_t slot=(size_t)(x-layout->x)/layout->stride;
		if(slot<layout->shown&&(uint32_t)(x-layout->x)%layout->stride<layout->item_width){
			hit.kind=DESKTOP_SHELL_TAB_HIT_DESKTOP;
			hit.index=layout->first+slot;
			return hit;
		}
	}
	if(layout->paged&&x>=layout->previous_x&&x<layout->previous_x+(int32_t)layout->page_width)
		hit.kind=DESKTOP_SHELL_TAB_HIT_PREVIOUS;
	else if(layout->paged&&x>=layout->next_x&&x<layout->next_x+(int32_t)layout->page_width)
		hit.kind=DESKTOP_SHELL_TAB_HIT_NEXT;
	return hit;
}
