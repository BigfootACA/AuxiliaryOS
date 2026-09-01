/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "display-client-capacity-selftest"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>

#define DISPLAY_CLIENT_CAPACITY_TEST_CLIENTS 40U

static display_client display_client_capacity_clients[DISPLAY_CLIENT_CAPACITY_TEST_CLIENTS];

static int display_client_capacity_added(device*dev){
	(void)dev;
	return 0;
}

static int display_client_capacity_selftest(void){
	unsigned registered=0;
	for(size_t i=0;i<ARRAYLEN(display_client_capacity_clients);i++){
		display_client*client=&display_client_capacity_clients[i];
		int r;
		if(!client->registered)*client=(display_client){.added=display_client_capacity_added};
		r=display_client_register(client);
		if(r!=0&&r!=EALREADY){
			log_error("display client %zu registration failed: %s",i,strerror(r));
			return r;
		}
		if(client->registered)registered++;
	}
	if(registered!=ARRAYLEN(display_client_capacity_clients))RET(EFAULT);
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	display_client_capacity,"display-client-capacity","display client dynamic capacity self test",
	display_client_capacity_selftest,SELFTEST_DEFAULT
);
