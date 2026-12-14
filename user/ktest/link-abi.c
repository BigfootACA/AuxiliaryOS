/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<sys/prctl.h>
#include<unistd.h>

extern void test_link_abi(void);
static unsigned failures;

void ktest_check(bool ok,const char*what){
	printf("  %s: %s\n",ok?"pass":"FAIL",what);
	if(!ok)failures++;
}

int main(int argc,char**argv){
	if(argc==1){
		char*args[]={(char*)"link-abi",(char*)"--admin",NULL};
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ADMIN,0,0,0))return 1;
		execv("/bin/link-abi",args);
		return 1;
	}
	if(argc!=2||strcmp(argv[1],"--admin"))return 1;
	test_link_abi();
	return failures!=0;
}
