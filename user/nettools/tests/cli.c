/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../netctl/netctl.h"
#include"tests.h"

static int parse_case(char*const argv[],int argc,int status,int command,
	const netctl_options*expected){
	netctl_options options;
	int at=-1;
	int r=netctl_parse(&options,argc,argv,&at);
	if(r!=status)return 0;
	if(r)return 1;
	if(at!=command)return 0;
	if(!expected)return 1;
	return options.json==expected->json&&options.wait==expected->wait&&
		options.timeout_ms==expected->timeout_ms;
}

int test_cli(void){
	char*defaults[]={"status"};
	char*all[]={"--json","--no-wait","--timeout","123","connect","wired"};
	char*joined[]={"--timeout=10","status"};
	char*zero[]={"--timeout","0","status"};
	char*too_long[]={"--timeout","300001","status"};
	char*text[]={"--timeout","slow","status"};
	char*missing[]={"--timeout"};
	char*no_command[]={"--json"};
	char*unknown[]={"--unknown","status"};
	char*parse_failed[]={"--json","--timeout","5"};
	netctl_options expected={.json=false,.wait=true,.timeout_ms=60000};
	netctl_options all_expected={.json=true,.wait=false,.timeout_ms=123};
	struct test_result r={0};
	test_check(&r,parse_case(defaults,1,0,0,&expected),
		"use the documented netctl option defaults");
	test_check(&r,parse_case(all,5,0,4,&all_expected),
		"parse all netctl options before the command");
	test_check(&r,parse_case(joined,2,EINVAL,0,NULL),
		"reject unsupported joined option syntax");
	test_check(&r,parse_case(zero,3,EINVAL,0,NULL),
		"reject a zero netctl timeout");
	test_check(&r,parse_case(too_long,3,EINVAL,0,NULL),
		"reject a netctl timeout above five minutes");
	test_check(&r,parse_case(text,3,EINVAL,0,NULL),
		"reject a non-numeric netctl timeout");
	test_check(&r,parse_case(missing,1,EINVAL,0,NULL),
		"reject a netctl timeout without a value");
	test_check(&r,parse_case(no_command,1,EINVAL,0,NULL),
		"require a netctl command after options");
	test_check(&r,parse_case(unknown,2,EINVAL,0,NULL),
		"reject an unknown netctl option");
	test_check(&r,parse_case(parse_failed,3,EINVAL,0,NULL),
		"leave the command position unset after parse failure");
	test_check(&r,!strcmp(net_error_name(EACCES),"AccessDenied")&&
		!strcmp(net_error_name(ESTALE),"Stale")&&
		!strcmp(net_error_name(EOPNOTSUPP),"NotSupported"),
		"map public netctl errors to stable names");
	printf("nettools CLI test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}
