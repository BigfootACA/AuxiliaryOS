/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_UTILS_OF_HOST_H
#define AUX_UTILS_OF_HOST_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef HAVE_uintn_t
typedef uintptr_t uintn_t;
#define HAVE_uintn_t
#endif
#ifndef HAVE_uint8_t
#define HAVE_uint8_t
#endif
#ifndef HAVE_uint16_t
#define HAVE_uint16_t
#endif
#ifndef HAVE_uint32_t
#define HAVE_uint32_t
#endif
#ifndef HAVE_uint64_t
#define HAVE_uint64_t
#endif
#ifndef HAVE_int32_t
#define HAVE_int32_t
#endif
#ifndef HAVE_size_t
#define HAVE_size_t
#endif
#ifndef HAVE_bool
#define HAVE_bool
#endif
#ifndef static_assert
#define static_assert _Static_assert
#endif
#ifndef PAGE_SIZE_BITS
#define PAGE_SIZE_BITS 12
#endif
#ifndef PHY_ADDR_BITS
#define PHY_ADDR_BITS 48
#endif

extern int of_path_offset(const void*blob,const char*path);

#endif
