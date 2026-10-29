/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"

int pkgd_main(int argc,char**argv);
int pkg_main(int argc,char**argv);
int apphost_main(int argc,char**argv);
int am_main(int argc,char**argv);
int pm_main(int argc,char**argv);

static const multicall_applet applets[]={
	{"pkgd",pkgd_main},
	{"pkg",pkg_main},
	{"apphost",apphost_main},
	{"pkgd-launch",apphost_main},
	{"am",am_main},
	{"pm",pm_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	return multicall_main("pkgd","pkgd",argc,argv,applets);
}
