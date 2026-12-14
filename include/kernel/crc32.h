/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CRC32_H
#define _KERNEL_CRC32_H
#include<stddef.h>
#include<stdint.h>
#ifdef __cplusplus
extern "C"{
#endif
/*
 * Compute the Castagnoli (CRC-32C) checksum. The initial and final values
 * are not inverted; callers use ~0 and ~result when that is required.
 */
extern uint32_t crc32c(uint32_t crc,const void*data,size_t length);
#ifdef __cplusplus
}
#endif
#endif
