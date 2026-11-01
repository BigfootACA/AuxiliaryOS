// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include"test-provider.h"

int wm_test_provider_register(int bus,const char*run,ipcbus_method_cb inject,void*userdata){
	char path[128];
	if(!run||!run[0]||strchr(run,'/')||strlen(run)>=32||!inject)return errno=EINVAL,-1;
	snprintf(path,sizeof(path),"/desktop/wm/test-%s",run);
	return ipcbus_create_method(bus,path,"Inject",inject,userdata);
}
