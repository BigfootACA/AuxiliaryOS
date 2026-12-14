/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_LIB_CRC32C_INTERNAL_H
#define _KERNEL_LIB_CRC32C_INTERNAL_H
#include<endian.h>
#include<stddef.h>
#include<stdint.h>

extern uint32_t crc32c_base(uint32_t crc,const void*data,size_t length);

#if defined(__aarch64__)&&__BYTE_ORDER==__LITTLE_ENDIAN
extern uint32_t crc32c_le_arm64(uint32_t crc,const void*data,size_t length);
#endif

#endif
