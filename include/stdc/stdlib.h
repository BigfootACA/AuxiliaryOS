#ifndef _STDLIB_H
#define _STDLIB_H
#ifdef __cplusplus
extern "C"{
#endif
#ifdef USER
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#endif
#if defined(noreturn)
extern noreturn void exit(int status);
extern noreturn void abort(void);
#endif
extern int atoi(const char*);
extern long atol(const char*);
extern long long atoll(const char*);
extern double atof(const char*);
extern float strtof(const char*,char**);
extern double strtod(const char*,char**);
extern long double strtold(const char*,char**);
extern long strtol(const char*,char**,int);
extern long long strtoll(const char*,char**,int);
extern unsigned long strtoul(const char*str,char**end,int base);
extern unsigned long long strtoull(const char*str,char**end,int base);
extern int rand(void);
extern void srand(unsigned);
#if defined(HAVE_size_t)
extern void*malloc(size_t size);
extern void*zalloc(size_t size);
extern void*calloc(size_t nmemb,size_t size);
extern void*memalign(size_t align,size_t size);
extern void*realloc(void*buffer,size_t size);
#define MB_CUR_MAX 4
#define MB_LEN_MAX 4
extern int mblen(const char*s,size_t n);
#if defined(HAVE_mbstate_t)
extern size_t mbrlen(const char*s,size_t n,mbstate_t*st);
#endif
#if defined(HAVE_wchar_t)
extern int mbtowc(wchar_t*,const char*,size_t);
extern size_t mbstowcs(wchar_t*ws,const char*s,size_t wn);
#endif
#endif
extern void free(void*buffer);
#ifdef __cplusplus
}
#endif
#endif
