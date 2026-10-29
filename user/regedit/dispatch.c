/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"

int regedit_main(int argc,char**argv);
int bcdedit_main(int argc,char**argv);

static const multicall_applet applets[]={
	{"regedit",regedit_main},
	{"bcdedit",bcdedit_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	return multicall_main("regedit","regedit",argc,argv,applets);
}
