/* POSIX scalar types layered on the libc fixed-width definitions. */
#ifndef _SYS_TYPES_H
#define _SYS_TYPES_H

#include<stddef.h>
#include<stdint.h>

typedef unsigned char u_char;
typedef unsigned short u_short;
typedef unsigned int u_int;
typedef unsigned long u_long;
typedef unsigned int uint;
typedef uint8_t u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;

typedef uint32_t uid_t;
typedef uint32_t gid_t;
typedef uint64_t ino_t;
typedef uint64_t nlink_t;
typedef int64_t blkcnt_t;
typedef int64_t blksize_t;
typedef long clock_t;
typedef unsigned useconds_t;

#endif
