#ifndef _IMPLEMENT_H
#define _IMPLEMENT_H
#ifdef __cplusplus
extern "C"{
#endif
#if defined(HAVE_size_t)&&!defined(_ASM_FILE)
#define DECL_WRAPPER(_ret,_name,_decl,_arg)\
	extern _ret(*impl_##_name) _decl;\
	extern _ret __##_name##_fallback _decl;
DECL_WRAPPER(void*,  memchr,      (const void*a1,int a2,size_t a3),                  (a1,a2,a3))
DECL_WRAPPER(void*,  memset,      (void*a1,int a2,size_t a3),                        (a1,a2,a3))
DECL_WRAPPER(int,    memcmp,      (const void*a1,const void*a2,size_t a3),           (a1,a2,a3))
DECL_WRAPPER(void*,  memcpy,      (void*a1,const void*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(void*,  memrchr,     (const void*a1,int a2,size_t a3),                  (a1,a2,a3))
DECL_WRAPPER(void*,  memmove,     (void*a1,const void*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(void*,  memzero,     (void*a1,size_t a2),                               (a1,a2))
DECL_WRAPPER(char*,  strncpy,     (char*a1,const char*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(char*,  strncat,     (char*a1,const char*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(int,    strncmp,     (const char*a1,const char*a2,size_t a3),           (a1,a2,a3))
DECL_WRAPPER(size_t, strxfrm,     (char*a1,const char*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(char*,  stpncpy,     (char*a1,const char*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(size_t, strnlen,     (const char*a1,size_t a2),                         (a1,a2))
DECL_WRAPPER(size_t, strcspn,     (const char*a1,const char*a2),                     (a1,a2))
DECL_WRAPPER(size_t, strspn,      (const char*a1,const char*a2),                     (a1,a2))
DECL_WRAPPER(size_t, strlen,      (const char*a1),                                   (a1))
DECL_WRAPPER(void*,  memccpy,     (void*a1,const void*a2,int a3,size_t a4),          (a1,a2,a3,a4))
DECL_WRAPPER(size_t, strlcat,     (char*a1,const char*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(size_t, strlcpy,     (char*a1,const char*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(size_t, strlncat,    (char*a1,const char*a2,size_t a3,size_t a4),       (a1,a2,a3,a4))
DECL_WRAPPER(void*,  memmem,      (const void*a1,size_t a2,const void*a3,size_t a4), (a1,a2,a3,a4))
DECL_WRAPPER(void*,  mempcpy,     (void*a1,const void*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(int,    strncasecmp, (const char*a1,const char*a2,size_t a3),           (a1,a2,a3))
DECL_WRAPPER(int,    strcasecmp,  (const char*a1,const char*a2),                     (a1,a2))
DECL_WRAPPER(char*,  strcpy,      (char*a1,const char*a2),                           (a1,a2))
DECL_WRAPPER(char*,  strcat,      (char*a1,const char*a2),                           (a1,a2))
DECL_WRAPPER(int,    strcmp,      (const char*a1,const char*a2),                     (a1,a2))
DECL_WRAPPER(int,    strcoll,     (const char*a1,const char*a2),                     (a1,a2))
DECL_WRAPPER(char*,  strchr,      (const char*a1,int a2),                            (a1,a2))
DECL_WRAPPER(char*,  strrchr,     (const char*a1,int a2),                            (a1,a2))
DECL_WRAPPER(char*,  strpbrk,     (const char*a1,const char*a2),                     (a1,a2))
DECL_WRAPPER(char*,  strstr,      (const char*a1,const char*a2),                     (a1,a2))
DECL_WRAPPER(char*,  strtok,      (char*a1,const char*a2),                           (a1,a2))
DECL_WRAPPER(char*,  stpcpy,      (char*a1,const char*a2),                           (a1,a2))
DECL_WRAPPER(char*,  strsep,      (char**a1,const char*a2),                          (a1,a2))
DECL_WRAPPER(int,    strverscmp,  (const char*a1,const char*a2),                     (a1,a2))
DECL_WRAPPER(char*,  strchrnul,   (const char*a1,int a2),                            (a1,a2))
DECL_WRAPPER(char*,  strcasestr,  (const char*a1,const char*a2),                     (a1,a2))
#undef DECL_WRAPPER
extern void*__memcpy_unaligned(void*a1,const void*a2,size_t a3);
extern void*__memcpy_simple(void*a1,const void*a2,size_t a3);
extern void*__memset_unaligned(void*a1,int a2,size_t a3);
extern void*__memset_simple(void*a1,int a2,size_t a3);
extern void*__memzero_unaligned(void*a1,size_t a2);
extern void*__memzero_use_memset(void*a1,size_t a2);
extern void*__memzero_simple(void*a1,size_t a2);
extern void libc_implement_init_fallback(void);
#endif
#ifdef __cplusplus
}
#endif
#endif
