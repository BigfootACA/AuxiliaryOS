/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"

int logd_applet_main(int argc,char**argv);
int logctl_main(int argc,char**argv);
int logcat_main(int argc,char**argv);

static const multicall_applet applets[]={
	{"logd",logd_applet_main},
	{"logcat",logcat_main},
	{"logctl",logctl_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	return multicall_main("logd","logd",argc,argv,applets);
}
