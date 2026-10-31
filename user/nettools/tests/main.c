/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"tests.h"

struct suite{
	const char*name;
	int(*run)(void);
};

int main(void){
	static const struct suite suites[]={
		{"values",test_values},
		{"profile",test_profile},
		{"supervisor",test_supervisor},
		{"owner",test_owner},
		{"dhcp-client",test_dhcp_client},
		{"dhcp-worker",test_dhcp_worker},
		{"cli",test_cli},
		{"applet",test_applet},
		{"telnetd",test_telnetd},
	};
	unsigned passed=0,failed=0;
	for(size_t i=0;i<sizeof(suites)/sizeof(suites[0]);i++){
		int result=suites[i].run();
		if(result<0)result=-result;
		if(result)failed+=(unsigned)result;
		else passed++;
	}
	printf("nettools self test done: %u suites passed, %u failed\n",
		passed,failed);
	return failed?1:0;
}
