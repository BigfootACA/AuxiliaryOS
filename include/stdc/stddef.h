#ifndef _STDDEF_H
#define _STDDEF_H
#ifdef __cplusplus
extern "C"{
#endif
#define NULL ((void*)0)
#define offsetof(type,member) __builtin_offsetof(type,member)
#define container_of(ptr,type,member) ((type*)(((void*)(ptr))-offsetof(type,member)))
#define container_val(name,ptr,type,member) type*name=((type*)(((void*)(ptr))-offsetof(type,member)))
#ifdef __cplusplus
}
#endif
#endif
