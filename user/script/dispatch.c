/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"

int scriptd_main(int argc,char**argv);
int script_ownership_main(int argc,char**argv);
int script_selftest_main(int argc,char**argv);

static const multicall_applet applets[]={
	{"script",scriptd_main},
	{"script-check",scriptd_main},
#ifdef SCRIPT_NATIVE
	{"script-ownership",script_ownership_main},
#endif
	{"script-selftest",script_selftest_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	return multicall_main("scriptd","script",argc,argv,applets);
}
