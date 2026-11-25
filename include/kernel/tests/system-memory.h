/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TESTS_SYSTEM_MEMORY_H
#define _KERNEL_TESTS_SYSTEM_MEMORY_H

#include<kernel/core/system-state.h>

/* Install a fixed sample; only its owner may replace or remove it. */
extern int system_memory_selftest_override(const system_memory*sample);

#endif
