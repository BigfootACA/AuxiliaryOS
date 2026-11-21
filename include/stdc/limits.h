#ifndef _LIMITS_H
#define _LIMITS_H
#include<defines.h>
#ifdef __cplusplus
extern "C"{
#endif
#define CHAR_BIT           8
#define SHORT_BIT          16
#define INT_BIT            32
#define LONG_BIT           (__SIZEOF_LONG__*CHAR_BIT)
#define LONG_LONG_BIT      64
#define CHAR_SIZE          1
#define SHORT_SIZE         2
#define INT_SIZE           4
#define LONG_SIZE          __SIZEOF_LONG__
#define LONG_LONG_SIZE     8
#ifdef __CHAR_UNSIGNED__
#define CHAR_MIN           0
#define CHAR_MAX           0xff
#else
#define CHAR_MIN           (-128)
#define CHAR_MAX           0x7f
#endif
#define SCHAR_MIN          (-128)
#define SCHAR_MAX          0x7f
#define SHORT_MIN          (-32767-1)
#define SHRT_MIN           SHORT_MIN
#define SHRT_MAX           SHORT_MAX
#define INT_MIN            (-2147483647-1)
#define LONG_LONG_MIN      (-LL(9223372036854775807)-1)
#define SHORT_MAX          0x7fff
#define INT_MAX            0x7fffffff
#define LONG_LONG_MAX      LL(0x7fffffffffffffff)
#define UCHAR_MAX          0xff
#define USHORT_MAX         0xffff
#define USHRT_MAX          USHORT_MAX
#define UINT_MAX           U(0xffffffff)
#define ULONG_LONG_MAX     ULL(0xffffffffffffffff)
#define LLONG_MIN          LONG_LONG_MIN
#define LLONG_MAX          LONG_LONG_MAX
#define ULLONG_MAX         ULONG_LONG_MAX
#define CHARCLASS_NAME_MAX 14
#define RE_DUP_MAX         255
#define PATH_MAX           4096
#define SIZE_1KB   (ULL(1024))
#define SIZE_2KB   (2    * SIZE_1KB)
#define SIZE_4KB   (4    * SIZE_1KB)
#define SIZE_8KB   (8    * SIZE_1KB)
#define SIZE_16KB  (16   * SIZE_1KB)
#define SIZE_32KB  (32   * SIZE_1KB)
#define SIZE_64KB  (64   * SIZE_1KB)
#define SIZE_128KB (128  * SIZE_1KB)
#define SIZE_256KB (256  * SIZE_1KB)
#define SIZE_512KB (512  * SIZE_1KB)
#define SIZE_1MB   (1024 * SIZE_1KB)
#define SIZE_2MB   (2    * SIZE_1MB)
#define SIZE_4MB   (4    * SIZE_1MB)
#define SIZE_8MB   (8    * SIZE_1MB)
#define SIZE_16MB  (16   * SIZE_1MB)
#define SIZE_32MB  (32   * SIZE_1MB)
#define SIZE_64MB  (64   * SIZE_1MB)
#define SIZE_128MB (128  * SIZE_1MB)
#define SIZE_256MB (256  * SIZE_1MB)
#define SIZE_512MB (512  * SIZE_1MB)
#define SIZE_1GB   (1024 * SIZE_1MB)
#define SIZE_2GB   (2    * SIZE_1GB)
#define SIZE_4GB   (4    * SIZE_1GB)
#define SIZE_8GB   (8    * SIZE_1GB)
#define SIZE_16GB  (16   * SIZE_1GB)
#define SIZE_32GB  (32   * SIZE_1GB)
#define SIZE_64GB  (64   * SIZE_1GB)
#define SIZE_128GB (128  * SIZE_1GB)
#define SIZE_256GB (256  * SIZE_1GB)
#define SIZE_512GB (512  * SIZE_1GB)
#define SIZE_1TB   (1024 * SIZE_1GB)
#define SIZE_2TB   (2    * SIZE_1TB)
#define SIZE_4TB   (4    * SIZE_1TB)
#define SIZE_8TB   (8    * SIZE_1TB)
#define SIZE_16TB  (16   * SIZE_1TB)
#define SIZE_32TB  (32   * SIZE_1TB)
#define SIZE_64TB  (64   * SIZE_1TB)
#define SIZE_128TB (128  * SIZE_1TB)
#define SIZE_256TB (256  * SIZE_1TB)
#define SIZE_512TB (512  * SIZE_1TB)
#define SIZE_1PB   (1024 * SIZE_1TB)
#if WORD_SIZE == 4
#define ULONG_MAX          UINT_MAX
#define LONG_MAX           INT_MAX
#define LONG_MIN           INT_MIN
#elif WORD_SIZE == 8
#define ULONG_MAX          ULONG_LONG_MAX
#define LONG_MAX           LONG_LONG_MAX
#define LONG_MIN           LONG_LONG_MIN
#else
#error word size unknown
#endif
#define UNSIGNED_CHAR_MAX  UCHAR_MAX
#define UNSIGNED_SHORT_MAX USHORT_MAX
#define UNSIGNED_INT_MAX   UINT_MAX
#define UNSIGNED_LONG_MAX  ULONG_MAX
#ifndef INT8_MIN
#define INT8_MIN           SCHAR_MIN
#endif
#ifndef INT16_MIN
#define INT16_MIN          SHORT_MIN
#endif
#ifndef INT32_MIN
#define INT32_MIN          INT_MIN
#endif
#ifndef INT64_MIN
#define INT64_MIN          LONG_LONG_MIN
#endif
#ifndef INT8_MAX
#define INT8_MAX           SCHAR_MAX
#endif
#ifndef INT16_MAX
#define INT16_MAX          SHORT_MAX
#endif
#ifndef INT32_MAX
#define INT32_MAX          INT_MAX
#endif
#ifndef INT64_MAX
#define INT64_MAX          LONG_LONG_MAX
#endif
#ifndef UINT8_MAX
#define UINT8_MAX          UNSIGNED_CHAR_MAX
#endif
#ifndef UINT16_MAX
#define UINT16_MAX         UNSIGNED_SHORT_MAX
#endif
#ifndef UINT32_MAX
#define UINT32_MAX         UNSIGNED_INT_MAX
#endif
#ifndef UINT64_MAX
#define UINT64_MAX         ULONG_LONG_MAX
#endif
#if WORD_SIZE == 4
#ifndef SIZE_MAX
#define SIZE_MAX           UINT32_MAX
#endif
#define SSIZE_MAX          INT32_MAX
#elif WORD_SIZE == 8
#ifndef SIZE_MAX
#define SIZE_MAX           UINT64_MAX
#endif
#define SSIZE_MAX          INT64_MAX
#else
#error word size unknown
#endif
#ifndef _ASM_FILE
_Static_assert(CHAR_SIZE==sizeof(char),"char size mismatch");
_Static_assert(SHORT_SIZE==sizeof(short),"short size mismatch");
_Static_assert(INT_SIZE==sizeof(int),"int size mismatch");
_Static_assert(LONG_SIZE==sizeof(long),"long size mismatch");
_Static_assert(LONG_LONG_SIZE==sizeof(long long),"long long size mismatch");
#endif
#if WORD_SIZE == 4
#define UINTN_MAX UINT32_MAX
#define INTN_MAX INT32_MAX
#define UINTN_MIN UINT32_MIN
#define INTN_MIN INT32_MIN
#elif WORD_SIZE == 8
#define UINTN_MAX UINT64_MAX
#define INTN_MAX INT64_MAX
#define UINTN_MIN UINT64_MIN
#define INTN_MIN INT64_MIN
#else
#error word size unknown
#endif
#ifdef __cplusplus
}
#endif
#endif
