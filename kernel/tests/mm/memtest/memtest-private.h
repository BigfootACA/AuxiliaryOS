/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_MM_MEMTEST_PRIVATE_H
#define KERNEL_TESTS_MM_MEMTEST_PRIVATE_H

#define TAG "memtest"
#include <defines.h>
#include <kernel/tests/selftest.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <list.h>
#include <readable.h>
#include <kernel/core/log.h>
#include <kernel/core/kernel.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/page.h>
#include <kernel/mm/fault.h>
#include <kernel/mm/memtest.h>

#define MEMTEST_MIN_SIZE (2*sizeof(uintn_t))
#define MEMTEST_DEF_SIZE SIZE_256KB
#define MEMTEST_MAX_LOG 8

#endif
