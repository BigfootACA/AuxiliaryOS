/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"

int esysmgr_applet_main(int argc,char**argv);
int esysctl_main(int argc,char**argv);

static const multicall_applet applets[]={
	{"esysmgr",esysmgr_applet_main},
	{"esysctl",esysctl_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	return multicall_main("esysmgr","esysmgr",argc,argv,applets);
}
