/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"

int bootmgrd_main(int argc,char**argv);
int efi_main(int argc,char**argv);

static const multicall_applet applets[]={
	{"bootd",bootmgrd_main},
	{"efi",efi_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	return multicall_main("bootd","bootd",argc,argv,applets);
}
