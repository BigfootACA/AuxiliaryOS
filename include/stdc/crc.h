#ifndef _CRC_H
#define _CRC_H
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif
extern uint32_t crc32(const void*buffer,size_t length);
extern uint32_t crc32_update(uint32_t value,const void*buffer,size_t length);
/* The kernel and libc.so each say whether the CPU has the CRC32 instructions. */
extern bool __libc_cpu_has_crc32(void);
#ifdef __cplusplus
}
#endif
#endif
