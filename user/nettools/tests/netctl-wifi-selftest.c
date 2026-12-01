/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* netctl's Wi-Fi profile lookup against a netd snapshot the test plays. */
#include"../netctl/netctl.h"

static int fake_snapshot(int bus,cJSON**out);
#define netctl_snapshot fake_snapshot
#include"../netctl/wifi.c"
#undef netctl_snapshot

/* netd's snapshot: the config revision sits in its root object. */
static int fake_snapshot(int bus,cJSON**out){
	(void)bus;
	*out=cJSON_Parse("{\"root\":{\"config_revision\":42},"
		"\"profiles\":[{\"id\":\"p1\",\"name\":\"Home\"}]}");
	return *out?0:ENOMEM;
}

int main(void){
	char id[64]={0};
	int revision=-1;
	unsigned failures=0;
	if(profile_id(0,"Home",id,sizeof(id),&revision)||strcmp(id,"p1")||revision!=42){
		failures++;
		printf("FAIL: a profile's id and the config revision come from the snapshot root\n");
	}
	printf("netctl wifi selftest: 1 checks, %u failures\n",failures);
	return failures?1:0;
}
