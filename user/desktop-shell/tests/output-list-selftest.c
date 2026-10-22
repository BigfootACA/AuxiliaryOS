/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../output-list.h"
#include<errno.h>
#include<stdio.h>
#include<stdint.h>
#include<sys/window.h>

static unsigned failures;

static void check(bool valid,const char*message){
	if(valid)return;
	failures++;
	fprintf(stderr,"FAIL: %s\n",message);
}

int main(void){
	desktop_shell_output_list list={0};
	for(unsigned index=0;index<64U;index++)
		check(
			desktop_shell_output_list_add(&list,1000U-index)==0,
			"dynamic output insertion succeeds"
		);
	check(
		list.count==64U&&list.capacity>=list.count&&
		desktop_shell_output_list_contains(&list,1000U)&&
		desktop_shell_output_list_contains(&list,937U),
		"the output list grows beyond the legacy device count"
	);
	errno=0;
	check(
		desktop_shell_output_list_add(&list,1000U)<0&&errno==EEXIST&&list.count==64U,
		"duplicate outputs are rejected without changing the list"
	);
	errno=0;
	check(
		desktop_shell_output_list_add(&list,UINT32_MAX)<0&&errno==EINVAL&&list.count==64U,
		"the reserved all-ones output index is rejected"
	);
	desktop_shell_output_list_sort(&list);
	check(
		list.items[0]==937U&&list.items[63]==1000U,
		"discovered output indices are sorted deterministically"
	);
	desktop_shell_output_list_destroy(&list);
	check(!list.items&&!list.count&&!list.capacity,"output list storage is released");
	if(failures)fprintf(stderr,"desktop-shell-output-list-selftest: %u failures\n",failures);
	return failures?1:0;
}
