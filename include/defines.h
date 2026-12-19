/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic defines
 *
 */

#ifndef _DEFINES_H
#define _DEFINES_H
#ifndef MIN
#define MIN(a, b) ({ \
	__typeof__(a) _min_a = (a); \
	__typeof__(b) _min_b = (b); \
	_min_b > _min_a ? _min_a : _min_b; \
})
#endif
#ifndef MAX
#define MAX(a, b) ({ \
	__typeof__(a) _max_a = (a); \
	__typeof__(b) _max_b = (b); \
	_max_b < _max_a ? _max_a : _max_b; \
})
#endif
#define EGO(expr,tag)do{expr;goto tag;}while(0)
#define EDONE(expr) EGO(expr,done)
#define SETERR(err) log_trace_errno(err,__FILE__,__LINE__,__func__)
#define SETXERR(err) SETERR(errno?:(err))
#define ERRDONE(err) EDONE(SETERR(err))
#define PSETERR(err) ({SETERR(err);NULL;})
#define ENUM(err) -SETERR(err)
#define ERET(err) do{return ENUM(err);}while(0)
#define XERET(err) do{return -SETXERR(err);}while(0)
#define EPRET(err) do{SETERR(err);return NULL;}while(0)
#define RET(e) do{return SETERR(e);}while(0)
#define CHKRET(expr) do{\
	int _ret=(expr);\
	if(unlikely(_ret!=0))RET(_ret);\
}while(0)
#define DONE(e) EDONE(SETERR(e))
#define XDONE(e) EDONE(SETXERR(e))
#define XRET(e,d) do{return SETERR((e)?:(d));}while(0)
#define EXRET(e) do{return SETXERR(e);}while(0)
#define EXPRET(e) do{SETXERR(e);return NULL;}while(0)
#define BOOL2STR(b) ((b)?"true":"false")
#define ARRAYLEN(a) (sizeof(a)/sizeof((a)[0]))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#ifdef _ASM_FILE
#define U(x) (x)
#define L(x) (x)
#define LL(x) (x)
#define UL(x) (x)
#define ULL(x) (x)
#else
#define U(x) (x##U)
#define L(x) (x##L)
#define LL(x) (x##LL)
#define UL(x) (x##UL)
#define ULL(x) (x##ULL)
#endif
#define BITS(v,b) (ULL(v)<<(b))
#define BIT(b) BITS(1,b)
#define BITMASK(b) (BIT(b)-1)
#define BITMASK_SHIFT(b,ls) (BITMASK(b)<<(ls))
#define BITS_GET(v,off,len) (((v)&BITMASK_SHIFT(len,off))>>(off))
#define BITS_SET(s,off,len,v) do{((s)|=((((uintn_t)(v))&BITMASK(len,off))<<(off)));}while(0)
#define XBITMASK(name) BITMASK(name##_BIT_LEN)
#define XBITMASK_SHIFT(name) BITMASK_SHIFT(name##_BIT_LEN,name##_BIT_OFF)
#define XBITS_GET(v,name) BITS_GET(v,name##_BIT_OFF,name##_BIT_LEN)
#define XBITS_SETV(s,name,v) BITS_SET(s,name##_BIT_OFF,name##_BIT_LEN,v)
#define XBITS_SET(s,name,vn) XBITS_SET(s,name,name##_VAL_##vn)
#define BITGEN8(v0) (((v0)&0xFF)<<0)
#define BITGEN16(v0,v1) ((BITGEN8(v0)<<8)|(BITGEN8(v1)<<0))
#define BITGEN32(v0,v1,v2,v3) ((BITGEN16(v0,v1)<<16)|BITGEN16(v2,v3)<<0)
#define BITGEN64(v0,v1,v2,v3,v4,v5,v6,v7) ((BITGEN32(v0,v1,v2,v3)<<32)|BITGEN32(v4,v5,v6,v7)<<0)
#define BITFILL8(v) BITGEN8(v)
#define BITFILL16(v) BITGEN16(v,v)
#define BITFILL32(v) BITGEN32(v,v,v,v)
#define BITFILL64(v) BITGEN64(v,v,v,v,v,v,v,v)
#define PAGE_SIZE (ULL(1)<<PAGE_SIZE_BITS)
#define PHY_ADDR_MAX BITMASK(PHY_ADDR_BITS)
#ifndef XSTRINGIFY
#define XSTRINGIFY(x) #x
#endif
#ifndef STRINGIFY
#define STRINGIFY(x) XSTRINGIFY(x)
#endif
#ifndef __COUNT_ARGS
#define __COUNT_ARGS(_0,_1,_2,_3,_4,_5,_6,_7,_8,_9,_10,_11,_12,_n,X...) _n
#endif
#ifndef COUNT_ARGS
#define COUNT_ARGS(X...) __COUNT_ARGS(,##X,12,11,10,9,8,7,6,5,4,3,2,1,0)
#endif
#ifndef __CONCAT
#define __CONCAT(a,b) a##b
#endif
#ifndef CONCATENATE
#define CONCATENATE(a,b) __CONCAT(a,b)
#endif
#if __SIZEOF_POINTER__==4
#define WORD_SIZE 4
#define BIT_LEN 32
#elif __SIZEOF_POINTER__==8
#define WORD_SIZE 8
#define BIT_LEN 64
#else
#error unsupported pointer size
#endif
#define IS_ENABLED(x) CONFIG_##x
#define round_up(val,alg) (((val)+(alg)-1)&~((alg)-1))
#define round_down(val,alg) ((val)&~((alg)-1))
#define cdecl_attr(attr...) __attribute__((attr))
#define cdecl_attr_visibility(visibility) cdecl_attr(__visibility__(#visibility))
#define cdecl_attr_msabi cdecl_attr(ms_abi)
#define cdecl_attr_hidden cdecl_attr_visibility(hidden)
#define cdecl_attr_used cdecl_attr(used)
#if defined(__clang__)
#define cdecl_attr_externally_visible
#else
#define cdecl_attr_externally_visible cdecl_attr(externally_visible)
#endif
#define cdecl_attr_unused cdecl_attr(unused)
#define cdecl_attr_packed cdecl_attr(packed)
#define cdecl_attr_constructor cdecl_attr(constructor)
#define cdecl_attr_no_stack_chk cdecl_attr(no_stack_protector)
#define cdecl_attr_printf(fmt,va) cdecl_attr(format(printf,fmt,va))
#define likely(x) __builtin_expect(!!(x),1)
#define unlikely(x) __builtin_expect(!!(x),0)
#define weak_func cdecl_attr(__weak__)
#define header_func static inline cdecl_attr_unused
#define force_inline cdecl_attr(__always_inline__)
#define has_bit(val,bit) (((val)&(bit))==(bit))
#ifndef AUXILIARYOS_NO_NORETURN_MACRO
#define noreturn _Noreturn
#endif
#define thread_local _Thread_local
#ifndef S_IRUSR
#define S_ISUID 04000
#define S_ISGID 02000
#define S_ISVTX 01000
#define S_IRUSR 0400
#define S_IWUSR 0200
#define S_IXUSR 0100
#define S_IRWXU 0700
#define S_IRGRP 0040
#define S_IWGRP 0020
#define S_IXGRP 0010
#define S_IRWXG 0070
#define S_IROTH 0004
#define S_IWOTH 0002
#define S_IXOTH 0001
#define S_IRWXO 0007
#endif
#ifndef R_OK
#define R_OK 4
#define W_OK 2
#define X_OK 1
#define F_OK 0
#endif
#ifndef _ASM_FILE
#ifdef __cplusplus
extern "C"{
#endif
typedef int runnable_t(void*);
extern int log_trace_errno(int err,const char*file,int line,const char*func);
#define HAVE_runnable_t
#ifdef __cplusplus
}
#endif
#endif
#endif
