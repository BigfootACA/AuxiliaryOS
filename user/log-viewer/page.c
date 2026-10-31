/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"log-viewer-private.h"

size_t log_viewer_page_count(size_t lines,size_t per_page){
	if(!lines||!per_page)return 0;
	return (lines-1U)/per_page+1U;
}

size_t log_viewer_page_clamp(size_t page,size_t pages){
	if(!pages)return 1;
	if(!page)return 1;
	return page<pages?page:pages;
}

size_t log_viewer_page_first(
	size_t page,size_t per_page,size_t lines,size_t*count
){
	size_t pages=log_viewer_page_count(lines,per_page),first,remaining,taken;
	page=log_viewer_page_clamp(page,pages);
	if(!pages){if(count)*count=0;return 0;}
	first=(page-1U)*per_page;
	remaining=lines-first;
	taken=remaining<per_page?remaining:per_page;
	if(count)*count=taken;
	return first;
}
