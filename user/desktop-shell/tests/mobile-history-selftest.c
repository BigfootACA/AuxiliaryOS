/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../mobile-history.h"
#include<errno.h>
#include<stdbool.h>
#include<stdio.h>

static unsigned failures;

static void check(bool valid,const char*message){
	if(valid)return;
	failures++;
	fprintf(stderr,"FAIL: %s\n",message);
}

int main(void){
	desktop_shell_mobile_history history={0};
	uint32_t view=UINT32_MAX;
	for(uint32_t index=0;index<64U;index++)
		check(desktop_shell_mobile_history_push(&history,index%3U)==0,
			"mobile history grows beyond the former eight-view depth");
	check(history.count==64U&&history.capacity>=history.count,
		"mobile history retains every pushed view");
	for(uint32_t index=64U;index;index--)
		check(desktop_shell_mobile_history_pop(&history,&view)==1&&view==(index-1U)%3U,
			"mobile back navigation returns views in reverse order");
	check(!history.count&&desktop_shell_mobile_history_pop(&history,&view)==0,
		"empty mobile history reports no previous view");
	check(desktop_shell_mobile_history_push(&history,7U)==0,
		"cleared mobile history remains reusable");
	desktop_shell_mobile_history_clear(&history);
	check(!history.count&&history.capacity>=64U,
		"clearing mobile history retains reusable storage");
	errno=0;
	check(desktop_shell_mobile_history_pop(NULL,&view)<0&&errno==EINVAL,
		"invalid mobile history operations are rejected");
	desktop_shell_mobile_history_destroy(&history);
	check(!history.items&&!history.count&&!history.capacity,
		"mobile history destruction releases dynamic storage");
	if(failures)fprintf(stderr,"desktop-shell-mobile-history-selftest: %u failures\n",failures);
	return failures?1:0;
}
