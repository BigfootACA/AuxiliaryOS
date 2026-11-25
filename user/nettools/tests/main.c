/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"tests.h"
#include<stdlib.h>

struct suite{
	const char*name;
	int(*run)(void);
};

int main(int argc,char**argv){
	static const struct suite suites[]={
		{"values",test_values},
		{"profile",test_profile},
		{"default-route",test_default_route},
		{"service",test_service},
		{"owner",test_owner},
		{"link",test_link},
		{"dhcp-client",test_dhcp_client},
		{"cli",test_cli},
		{"applet",test_applet},
		{"telnetd",test_telnetd},
		{"dhcp-server",test_dhcp_server},
		{"wifi",test_wifi},
		{"secrets",test_secrets},
		{"dns-wire",test_dns_wire},
		{"dns-cache",test_dns_cache},
		{"dns-scope",test_dns_scope},
		{"dns-bus",test_dns_bus},
		{"http",test_http},
		{"ntp-service",ntpd_selftest},
		{"validate",test_validate},
		{"vpn",test_vpn},
	};
	unsigned passed=0,failed=0;
	const char*only=getenv("NETTOOLS_TEST_ONLY");
	bool selected=false;
	for(size_t i=0;i<sizeof(suites)/sizeof(suites[0]);i++){
		if(only&&strcmp(only,suites[i].name))continue;
		if(argc==3&&!strcmp(argv[1],"--only")&&strcmp(argv[2],suites[i].name))
			continue;
		selected=true;
		int result=suites[i].run();
		if(result<0)result=-result;
		if(result)failed+=(unsigned)result;
		else passed++;
	}
	if((only||(argc==3&&!strcmp(argv[1],"--only")))&&!selected){
		fprintf(stderr,"nettools self test: no suite named %s\n",
			argc==3&&!strcmp(argv[1],"--only")?argv[2]:only);
		return 2;
	}
	printf("nettools self test done: %u suites passed, %u failed\n",
		passed,failed);
	return failed?1:0;
}
