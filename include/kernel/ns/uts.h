/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NS_UTS_H
#define _KERNEL_NS_UTS_H
#include<defines.h>
#include<stdint.h>
#include<kernel/core/spinlock.h>
#include<kernel/ns/namespace.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct uts_namespace uts_namespace;
struct uts_namespace{
	ns_common ns;
	spinlock lock;
	char nodename[65];
	char domainname[65];
};

/* Referenced current namespace; the caller drops it with ns_put(). */
extern uts_namespace*uts_current(void);
extern int uts_set_name(uts_namespace*ns,bool domain,const char*name,size_t len);
#ifdef __cplusplus
}
#endif
#endif
