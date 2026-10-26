#ifndef _STDINT_H
#define _STDINT_H
#include<defines.h>
#ifdef __cplusplus
extern "C"{
#endif
#ifdef USER
#include<assert.h>
#endif
typedef signed char int8_t;
typedef short      int16_t;
typedef int        int32_t;
typedef long long  int64_t;
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
#if defined(__SIZEOF_INT128__)
typedef __int128          int128_t;
typedef unsigned __int128 uint128_t;
#endif
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#if defined(__SIZEOF_INT128__)
typedef uint128_t u128;
#endif
#define FMT_H8 "x"
#define FMT_H16 "x"
#define FMT_H32 "x"
#define FMT_H64 "llx"
#define FMT_HS "zx"
#define FMT_S "zu"
#define FMT_U8 "u"
#define FMT_U16 "u"
#define FMT_U32 "u"
#define FMT_U64 "llu"
#define FMT_S "zu"
#define FMT_8 "d"
#define FMT_16 "d"
#define FMT_32 "d"
#define FMT_64 "lld"
#define FMT_SS "zd"
#if WORD_SIZE == 4
typedef uint32_t uintn_t;
typedef int32_t intn_t;
typedef int ssize_t;
typedef unsigned int size_t;
#define HAVE_uintn_t
#define HAVE_intn_t
#define FMT_N FMT_32
#define FMT_UN FMT_U32
#define FMT_HN FMT_H32
#elif WORD_SIZE == 8
typedef uint64_t uintn_t;
typedef int64_t intn_t;
typedef long ssize_t;
typedef unsigned long size_t;
#define HAVE_uintn_t
#define HAVE_intn_t
#define FMT_N FMT_64
#define FMT_UN FMT_U64
#define FMT_HN FMT_H64
#else
#error word size unknown
#endif
#if defined(HAVE_intn_t)
typedef ssize_t intptr_t;
typedef ssize_t ptrdiff_t;
#define HAVE_intptr_t
#define HAVE_ptrdiff_t
#define INTPTR_MAX __INTPTR_MAX__
#define INTPTR_MIN (-__INTPTR_MAX__-1)
#define PTRDIFF_MAX __PTRDIFF_MAX__
#define PTRDIFF_MIN (-__PTRDIFF_MAX__-1)
#endif
#if defined(HAVE_uintn_t)
typedef size_t uintptr_t;
#define HAVE_uintptr_t
#define UINTPTR_MAX __UINTPTR_MAX__
#ifndef SIZE_MAX
#define SIZE_MAX __SIZE_MAX__
#endif
#endif
typedef int mode_t;
typedef uint64_t dev_t;
typedef int32_t pid_t;
typedef int64_t off_t;
typedef int64_t time_t;
typedef int8_t int_fast8_t;
typedef int16_t int_fast16_t;
typedef int32_t int_fast32_t;
typedef int64_t int_fast64_t;
typedef uint8_t uint_fast8_t;
typedef uint16_t uint_fast16_t;
typedef uint32_t uint_fast32_t;
typedef uint64_t uint_fast64_t;
typedef int8_t int_least8_t;
typedef int16_t int_least16_t;
typedef int32_t int_least32_t;
typedef int64_t int_least64_t;
typedef uint8_t uint_least8_t;
typedef uint16_t uint_least16_t;
typedef uint32_t uint_least32_t;
typedef uint64_t uint_least64_t;
_Static_assert(sizeof(int8_t)==1,"int8_t size mismatch");
_Static_assert((int8_t)-1<0,"int8_t must be signed");
_Static_assert(sizeof(int16_t)==2,"int16_t size mismatch");
_Static_assert(sizeof(int32_t)==4,"int32_t size mismatch");
_Static_assert(sizeof(int64_t)==8,"int64_t size mismatch");
#if defined(__SIZEOF_INT128__)
_Static_assert(sizeof(int128_t)==16,"int128_t size mismatch");
#endif
_Static_assert(sizeof(uint8_t)==1,"uint8_t size mismatch");
_Static_assert(sizeof(uint16_t)==2,"uint16_t size mismatch");
_Static_assert(sizeof(uint32_t)==4,"uint32_t size mismatch");
_Static_assert(sizeof(uint64_t)==8,"uint64_t size mismatch");
#if defined(__SIZEOF_INT128__)
_Static_assert(sizeof(uint128_t)==16,"uint128_t size mismatch");
#endif
_Static_assert(sizeof(intn_t)==sizeof(void*),"intn_t size mismatch");
_Static_assert(sizeof(uintn_t)==sizeof(void*),"uintn_t size mismatch");
_Static_assert(sizeof(size_t)==sizeof(void*),"size_t size mismatch");
_Static_assert(sizeof(ssize_t)==sizeof(void*),"ssize_t size mismatch");
#define HAVE_int8_t
#define HAVE_int16_t
#define HAVE_int32_t
#define HAVE_int64_t
#if defined(__SIZEOF_INT128__)
#define HAVE_int128_t
#endif
#define HAVE_ssize_t
#define HAVE_uint8_t
#define HAVE_uint16_t
#define HAVE_uint32_t
#define HAVE_uint64_t
#if defined(__SIZEOF_INT128__)
#define HAVE_uint128_t
#endif
#define HAVE_size_t
#define HAVE_u8
#define HAVE_u16
#define HAVE_u32
#define HAVE_u64
#define HAVE_off_t
#define HAVE_time_t
#define HAVE_mode_t
#define HAVE_dev_t
#define HAVE_pid_t
#define INT8_C(c) __INT8_C(c)
#define INT16_C(c) __INT16_C(c)
#define INT32_C(c) __INT32_C(c)
#define INT64_C(c) __INT64_C(c)
#define UINT8_C(c) __UINT8_C(c)
#define UINT16_C(c) __UINT16_C(c)
#define UINT32_C(c) __UINT32_C(c)
#define UINT64_C(c) __UINT64_C(c)
#ifndef INT8_MIN
#define INT8_MIN (-__INT8_MAX__-1)
#endif
#ifndef INT16_MIN
#define INT16_MIN (-__INT16_MAX__-1)
#endif
#ifndef INT32_MIN
#define INT32_MIN (-__INT32_MAX__-1)
#endif
#ifndef INT64_MIN
#define INT64_MIN (-__INT64_MAX__-1)
#endif
#ifndef INT8_MAX
#define INT8_MAX __INT8_MAX__
#endif
#ifndef INT16_MAX
#define INT16_MAX __INT16_MAX__
#endif
#ifndef INT32_MAX
#define INT32_MAX __INT32_MAX__
#endif
#ifndef INT64_MAX
#define INT64_MAX __INT64_MAX__
#endif
#ifndef UINT8_MAX
#define UINT8_MAX __UINT8_MAX__
#endif
#ifndef UINT16_MAX
#define UINT16_MAX __UINT16_MAX__
#endif
#ifndef UINT32_MAX
#define UINT32_MAX __UINT32_MAX__
#endif
#ifndef UINT64_MAX
#define UINT64_MAX __UINT64_MAX__
#endif
#ifdef __cplusplus
}
#endif
#endif
