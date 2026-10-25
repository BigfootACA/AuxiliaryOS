#ifndef _STRING_H
#define _STRING_H
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#ifdef __cplusplus
extern "C"{
#endif
#define strerr strerror(errno)
#if defined(HAVE_size_t)
extern int bcmp(const void*s1,const void*s2,size_t n);
extern void bzero(void*s,size_t n);
extern void bcopy(const void*s1,void*s2,size_t n);
extern void*memcpy(void*,const void*,size_t);
extern void*memmove(void*,const void*,size_t);
extern void*memset(void*,int,size_t);
extern void*memzero(void*dest,size_t n);
extern int memcmp(const void*,const void*,size_t);
extern void*memchr(const void*,int,size_t);
extern char*strncpy(char*,const char*,size_t);
extern char*strncat(char*,const char*,size_t);
extern int strncmp(const char*,const char*,size_t);
extern size_t strxfrm(char*,const char*,size_t);
extern char*stpncpy(char*,const char*,size_t);
extern size_t strnlen(const char*,size_t);
extern size_t strcspn(const char*,const char*);
extern size_t strspn(const char*,const char*);
extern size_t strlen(const char*);
extern char*strndup(const char*,size_t);
extern void*memccpy(void*,const void*,int,size_t);
extern size_t strlcat(char*,const char*,size_t);
extern size_t strlcpy(char*,const char*,size_t);
extern size_t strlncat(char*,const char*,size_t,size_t);
extern void*memdup(const void*,size_t);
extern void explicit_bzero(void*,size_t);
extern void*memmem(const void*,size_t,const void*,size_t);
extern void*memrchr(const void*,int,size_t);
extern void*mempcpy(void*,const void*,size_t);
extern int strncasecmp(const char*,const char*,size_t);
#if defined(HAVE_uint64_t)
extern size_t hexlen(uint64_t val);
extern size_t hex2str(char*buff,uint64_t val);
#endif
extern int strerror_r(int,char*,size_t);
#endif
extern char*index(const char*,int);
extern char*rindex(const char*,int);
extern const char*strerror(int);
extern int strcasecmp(const char*,const char*);
extern char*strcpy(char*,const char*);
extern char*strcat(char*,const char*);
extern int strcmp(const char*,const char*);
extern int strcoll(const char*,const char*);
extern char*strchr(const char*,int);
extern char*strrchr(const char*,int);
extern char*strpbrk(const char*,const char*);
extern char*strstr(const char*,const char*);
extern char*strtok(char*,const char*);
extern char*strtok_r(char*,const char*,char**);
extern char*stpcpy(char*,const char*);
extern char*strdup(const char*);
extern char*strsep(char**,const char*);
extern int strverscmp(const char*,const char*);
extern char*strchrnul(const char*,int);
extern char*strcasestr(const char*,const char*);
#if defined(HAVE_bool)
extern bool string_is_true(const char*string);
extern bool string_is_false(const char*string);
#endif
#ifdef __cplusplus
}
#endif
#endif
