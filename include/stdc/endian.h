#ifndef _ENDIAN_H
#define _ENDIAN_H

#include<stdint.h>

#define __LITTLE_ENDIAN 1234
#define __BIG_ENDIAN 4321
#define __PDP_ENDIAN 3412
#define LITTLE_ENDIAN __LITTLE_ENDIAN
#define BIG_ENDIAN __BIG_ENDIAN
#define PDP_ENDIAN __PDP_ENDIAN

#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
#define __BYTE_ORDER __LITTLE_ENDIAN
#define BYTE_ORDER LITTLE_ENDIAN
#define htobe16(value) __builtin_bswap16((uint16_t)(value))
#define htole16(value) ((uint16_t)(value))
#define be16toh(value) __builtin_bswap16((uint16_t)(value))
#define le16toh(value) ((uint16_t)(value))
#define htobe32(value) __builtin_bswap32((uint32_t)(value))
#define htole32(value) ((uint32_t)(value))
#define be32toh(value) __builtin_bswap32((uint32_t)(value))
#define le32toh(value) ((uint32_t)(value))
#define htobe64(value) __builtin_bswap64((uint64_t)(value))
#define htole64(value) ((uint64_t)(value))
#define be64toh(value) __builtin_bswap64((uint64_t)(value))
#define le64toh(value) ((uint64_t)(value))
#else
#define __BYTE_ORDER __BIG_ENDIAN
#define BYTE_ORDER BIG_ENDIAN
#define htobe16(value) ((uint16_t)(value))
#define htole16(value) __builtin_bswap16((uint16_t)(value))
#define be16toh(value) ((uint16_t)(value))
#define le16toh(value) __builtin_bswap16((uint16_t)(value))
#define htobe32(value) ((uint32_t)(value))
#define htole32(value) __builtin_bswap32((uint32_t)(value))
#define be32toh(value) ((uint32_t)(value))
#define le32toh(value) __builtin_bswap32((uint32_t)(value))
#define htobe64(value) ((uint64_t)(value))
#define htole64(value) __builtin_bswap64((uint64_t)(value))
#define be64toh(value) ((uint64_t)(value))
#define le64toh(value) __builtin_bswap64((uint64_t)(value))
#endif

#endif
