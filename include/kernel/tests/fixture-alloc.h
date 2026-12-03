/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_FIXTURE_ALLOC_H
#define KERNEL_TESTS_FIXTURE_ALLOC_H
#include<stdlib.h>
#include<errno.h>

static inline void*fixture_alloc(size_t size,unsigned*fail_after){
	if(*fail_after&&!--*fail_after){errno=ENOMEM;return NULL;}
	return zalloc(size);
}
#endif
