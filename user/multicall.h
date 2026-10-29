/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef MULTICALL_H
#define MULTICALL_H

#include<stddef.h>

typedef int(*multicall_fn)(int,char**);

typedef struct multicall_applet{
	const char*name;
	multicall_fn fn;
}multicall_applet;

int multicall_main(const char*binary,const char*fallback,int argc,char**argv,
	const multicall_applet*applets);

#endif
