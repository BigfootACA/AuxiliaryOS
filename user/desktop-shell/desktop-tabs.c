/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"desktop-tabs.h"

#define DESKTOP_SHELL_TAB_START_X 88U
#define DESKTOP_SHELL_TAB_RIGHT_RESERVE 80U
#define DESKTOP_SHELL_TAB_WIDTH 32U
#define DESKTOP_SHELL_TAB_STRIDE 36U
#define DESKTOP_SHELL_TAB_PAGE_WIDTH 24U
#define DESKTOP_SHELL_TAB_PAGE_GAP 4U
#define DESKTOP_SHELL_TAB_MAX_VISIBLE 8U

desktop_shell_tab_layout desktop_shell_tab_layout_make(
	uint32_t width,size_t count,size_t requested_page
){
	desktop_shell_tab_layout layout={
		.x=DESKTOP_SHELL_TAB_START_X,
		.end_x=DESKTOP_SHELL_TAB_START_X,
		.stride=DESKTOP_SHELL_TAB_STRIDE,
		.item_width=DESKTOP_SHELL_TAB_WIDTH,
		.page_width=DESKTOP_SHELL_TAB_PAGE_WIDTH,
	};
	uint32_t available,reserve;
	size_t capacity;
	if(!count||width<=DESKTOP_SHELL_TAB_START_X+DESKTOP_SHELL_TAB_RIGHT_RESERVE)
		return layout;
	available=width-DESKTOP_SHELL_TAB_START_X-DESKTOP_SHELL_TAB_RIGHT_RESERVE;
	capacity=available/DESKTOP_SHELL_TAB_STRIDE;
	if(capacity>DESKTOP_SHELL_TAB_MAX_VISIBLE)capacity=DESKTOP_SHELL_TAB_MAX_VISIBLE;
	if(!capacity)return layout;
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
	if(!layout||y<6||y>=34)return hit;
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
