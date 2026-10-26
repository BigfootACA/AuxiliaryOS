/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* POSIX dynamic loading interface. */
#ifndef _DLFCN_H
#define _DLFCN_H

#include<stddef.h>

#ifdef __cplusplus
extern "C"{
#endif

#define RTLD_LAZY     0x0001
#define RTLD_NOW      0x0002
#define RTLD_NOLOAD   0x0004
#define RTLD_DEEPBIND 0x0008
#define RTLD_GLOBAL   0x0100
#define RTLD_LOCAL    0x0000
#define RTLD_NODELETE 0x1000

#define RTLD_DEFAULT ((void*)0)
#define RTLD_NEXT ((void*)-1)

typedef struct{
	const char*dli_fname;
	void*dli_fbase;
	const char*dli_sname;
	void*dli_saddr;
}Dl_info;

extern void*dlopen(const char*file,int mode);
extern void*dlsym(void*handle,const char*name);
extern int dlclose(void*handle);
extern char*dlerror(void);
extern int dladdr(const void*address,Dl_info*info);

#ifdef __cplusplus
}
#endif
#endif
