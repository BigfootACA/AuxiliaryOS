#ifndef LIBZIP_KERNEL_ZLIB_H
#define LIBZIP_KERNEL_ZLIB_H

#include<stdint.h>
#include<crc.h>

typedef unsigned char Bytef;
typedef uint32_t uInt;
typedef uint32_t uLong;

#define Z_NULL ((void*)0)

static inline uint32_t libzip_crc32(uint32_t crc,const Bytef*buffer,uInt length){
	return buffer?crc32_update(crc,buffer,length):crc;
}
#define crc32(crc,buffer,length) libzip_crc32((crc),(buffer),(length))
#define zError(error) "compression error"

#endif
