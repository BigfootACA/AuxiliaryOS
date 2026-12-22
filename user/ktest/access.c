/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<string.h>
#include"access.h"

static access_test*tests;

void ktest_access_register(access_test*test){
	test->next=tests;
	tests=test;
}

bool ktest_access_run(const char*name){
	bool found=false;
	for(access_test*test=tests;test;test=test->next){
		if(name?strcmp(test->name,name):test->explicit_only)continue;
		test->run();
		found=true;
	}
	return found;
}
