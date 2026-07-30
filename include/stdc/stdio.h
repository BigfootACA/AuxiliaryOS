#ifndef _STDIO_H
#define _STDIO_H
#ifdef __cplusplus
extern "C"{
#endif
#ifdef USER
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#endif
#define EOF (-1)
#if defined(HAVE_ssize_t)
#if defined(cdecl_attr_printf)
extern ssize_t printf(const char*fmt,...) cdecl_attr_printf(1,2);
extern ssize_t sprintf(char*buf,const char*fmt,...) cdecl_attr_printf(2,3);
extern ssize_t snprintf(char*buf,size_t cnt,const char*fmt,...) cdecl_attr_printf(3,4);
extern ssize_t snlprintf(char*buf,size_t cnt,const char*fmt,...) cdecl_attr_printf(3,4);
#endif
extern ssize_t asprintf(char**str,const char*fmt,...);
#if defined(HAVE_va_list)
extern ssize_t vprintf(const char*fmt,va_list va);
extern ssize_t vsprintf(char*buf,const char*fmt,va_list va);
extern ssize_t vasprintf(char**str,const char*fmt,va_list va);
#if defined(HAVE_size_t)
extern ssize_t vsnprintf(char*buf,size_t cnt,const char*fmt,va_list va);
extern ssize_t vsnlprintf(char*buf,size_t cnt,const char*fmt,va_list va);
#endif
#endif
#endif
extern int putchar(char ch);
extern int puts(const char*str);
extern int put(const char*str);
extern int rename(const char*old,const char*new);
#ifdef __cplusplus
}
#endif
#endif
