#ifndef _CRC_H
#define _CRC_H
#include<stddef.h>
#include<stdint.h>
#ifdef __cplusplus
extern "C"{
#endif
extern uint32_t crc32(const void*buffer,size_t length);
extern uint32_t crc32_update(uint32_t value,const void*buffer,size_t length);
#ifdef __cplusplus
}
#endif
#endif
