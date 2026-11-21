/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_CORE_IOVEC_H
#define _KERNEL_CORE_IOVEC_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>

/* One vector element after its user metadata has been imported once. */
typedef struct kernel_iovec{
	uintn_t base;
	size_t length;
}kernel_iovec;

#endif
