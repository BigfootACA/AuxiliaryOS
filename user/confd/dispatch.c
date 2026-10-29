/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"

int confd_main(int argc,char**argv);
int confctl_main(int argc,char**argv);

static const multicall_applet applets[]={
	{"confd",confd_main},
	{"confctl",confctl_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	return multicall_main("confd","confd",argc,argv,applets);
}
