#ifndef _STDLIB_H
#define _STDLIB_H
#include<stddef.h>
#include<stdint.h>
#ifdef __cplusplus
extern "C"{
#endif
#ifdef USER
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#endif
extern _Noreturn void exit(int status);
extern _Noreturn void abort(void);
extern int atoi(const char*);
extern long atol(const char*);
extern long long atoll(const char*);
extern int abs(int value);
extern long labs(long value);
extern long long llabs(long long value);
extern double atof(const char*);
extern float strtof(const char*,char**);
extern double strtod(const char*,char**);
extern long double strtold(const char*,char**);
extern long strtol(const char*,char**,int);
extern long long strtoll(const char*,char**,int);
extern unsigned long strtoul(const char*str,char**end,int base);
extern unsigned long long strtoull(const char*str,char**end,int base);
extern char*getenv(const char*name);
// putenv keeps string itself in the environment; setenv copies
extern int setenv(const char*name,const char*value,int overwrite);
extern int unsetenv(const char*name);
extern int putenv(char*string);
extern int clearenv(void);
#ifdef USER
extern int mkstemp(char*template);
extern int mkostemp(char*template,int flags);
extern char*mkdtemp(char*template);
#endif
extern int rand(void);
extern void srand(unsigned);
#if defined(HAVE_size_t)
#ifdef USER
extern int posix_openpt(int flags);
extern int grantpt(int fd);
extern int unlockpt(int fd);
extern int ptsname_r(int fd,char*buffer,size_t length);
extern char*ptsname(int fd);
#endif
extern void*malloc(size_t size);
extern void*zalloc(size_t size);
extern void*calloc(size_t nmemb,size_t size);
extern void*memalign(size_t align,size_t size);
extern void*realloc(void*buffer,size_t size);
extern void qsort(void*base,size_t nmemb,size_t size,int(*compar)(const void*,const void*));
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
