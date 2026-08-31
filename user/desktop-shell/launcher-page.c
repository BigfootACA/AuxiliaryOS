/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"launcher-page.h"

desktop_shell_launcher_page desktop_shell_launcher_page_make(
	size_t count,size_t capacity,size_t requested_page
){
	desktop_shell_launcher_page layout={0};
	if(!capacity)capacity=1;
	layout.capacity=capacity;
	layout.page_count=count/capacity+(count%capacity!=0);
	if(!count)layout.page_count=1;
	layout.page=requested_page<layout.page_count?requested_page:layout.page_count-1U;
	layout.first=layout.page*capacity;
	layout.shown=count-layout.first<capacity?count-layout.first:capacity;
	layout.paged=layout.page_count>1U;
	return layout;
}
