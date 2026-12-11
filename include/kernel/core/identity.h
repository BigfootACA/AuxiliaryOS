/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CORE_IDENTITY_H
#define _KERNEL_CORE_IDENTITY_H
#include<stdint.h>

typedef struct kernel_identity{
	char sysname[65];
	char release[65];
	char version[65];
	char machine[65];
	char nodename[65];
	char build_id[65];
	char compiler[65];
}kernel_identity;

/* The values uname reports, from one coherent snapshot of the UTS names. */
extern void kernel_identity_get(kernel_identity*out);
#endif
