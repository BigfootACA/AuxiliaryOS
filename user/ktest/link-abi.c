/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdbool.h>
#include<stdio.h>

extern void test_link_abi(void);
static unsigned failures;

void ktest_check(bool ok,const char*what){
	printf("  %s: %s\n",ok?"pass":"FAIL",what);
	if(!ok)failures++;
}

int main(void){
	test_link_abi();
	return failures!=0;
}
