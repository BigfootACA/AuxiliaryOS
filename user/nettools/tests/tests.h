/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETTOOLS_TESTS_H
#define NETTOOLS_TESTS_H

#include<errno.h>
#include<stdio.h>
#include<string.h>

struct test_result{
	unsigned passed;
	unsigned failed;
};

static inline void test_check(struct test_result*r,bool ok,const char*name){
	if(ok){
		r->passed++;
		printf("PASS: %s\n",name);
	}
	else{
		r->failed++;
		printf("FAIL: %s\n",name);
	}
}

extern int test_values(void);
extern int test_profile(void);
extern int test_default_route(void);
extern int test_service(void);
extern int test_owner(void);
extern int test_link(void);
extern int test_dhcp_client(void);
extern int test_cli(void);
extern int test_applet(void);
extern int test_telnetd(void);
extern int test_dhcp_server(void);
extern int test_wifi(void);
extern int test_secrets(void);
extern int test_dns_wire(void);
extern int test_dns_cache(void);
extern int test_dns_scope(void);
extern int test_dns_bus(void);
extern int test_http(void);
extern int ntpd_selftest(void);
extern int test_validate(void);
extern int test_vpn(void);
extern void test_vpn_wire(struct test_result*t);
extern int telnetd_test_listener_cleanup(int listener,int*remaining);
extern int telnetd_test_listener_cloexec(void);
extern int telnetd_test_master_cleanup(int master,int source,int*replacement,int*remaining);

#endif
