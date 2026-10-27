#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<implement.h>

#define DECL_WRAPPER(_ret,_name,_decl,_arg)\
	_ret(*impl_##_name) _decl=__##_name##_fallback;\
	weak_func cdecl_attr_used cdecl_attr_externally_visible _ret _name _decl{\
		assert(impl_##_name!=NULL);\
		return impl_##_name _arg;\
	}

DECL_WRAPPER(void*,  memchr,      (const void*a1,int a2,size_t a3),                  (a1,a2,a3))
DECL_WRAPPER(void*,  memset,      (void*a1,int a2,size_t a3),                        (a1,a2,a3))
DECL_WRAPPER(int,    memcmp,      (const void*a1,const void*a2,size_t a3),           (a1,a2,a3))
DECL_WRAPPER(void*,  memcpy,      (void*a1,const void*a2,size_t a3),                 (a1,a2,a3))
DECL_WRAPPER(void*,  memrchr,     (const void*a1,int a2,size_t a3),                  (a1,a2,a3))
DECL_WRAPPER(void*,  memzero,     (void*a1,size_t a2),                               (a1,a2))
DECL_WRAPPER(void*,  memmove,     (void*a1,const void*a2,size_t a3),                 (a1,a2,a3))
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

void libc_implement_init_fallback(void){
	impl_memchr=__memchr_fallback;
	impl_memset=__memset_fallback;
	impl_memcmp=__memcmp_fallback;
	impl_memcpy=__memcpy_fallback;
	impl_memrchr=__memrchr_fallback;
	impl_memmove=__memmove_fallback;
	impl_memzero=__memzero_fallback;
	impl_strncpy=__strncpy_fallback;
	impl_strncat=__strncat_fallback;
	impl_strncmp=__strncmp_fallback;
	impl_strxfrm=__strxfrm_fallback;
	impl_stpncpy=__stpncpy_fallback;
	impl_strnlen=__strnlen_fallback;
	impl_strcspn=__strcspn_fallback;
	impl_strspn=__strspn_fallback;
	impl_strlen=__strlen_fallback;
	impl_memccpy=__memccpy_fallback;
	impl_strlcat=__strlcat_fallback;
	impl_strlcpy=__strlcpy_fallback;
	impl_strlncat=__strlncat_fallback;
	impl_memmem=__memmem_fallback;
	impl_mempcpy=__mempcpy_fallback;
	impl_strncasecmp=__strncasecmp_fallback;
	impl_strcasecmp=__strcasecmp_fallback;
	impl_strcpy=__strcpy_fallback;
	impl_strcat=__strcat_fallback;
	impl_strcmp=__strcmp_fallback;
	impl_strcoll=__strcoll_fallback;
	impl_strchr=__strchr_fallback;
	impl_strrchr=__strrchr_fallback;
	impl_strpbrk=__strpbrk_fallback;
	impl_strstr=__strstr_fallback;
	impl_strtok=__strtok_fallback;
	impl_stpcpy=__stpcpy_fallback;
	impl_strsep=__strsep_fallback;
	impl_strverscmp=__strverscmp_fallback;
	impl_strchrnul=__strchrnul_fallback;
	impl_strcasestr=__strcasestr_fallback;
}
