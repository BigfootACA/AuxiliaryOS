#include<stddef.h>
#include<pthread.h>
#include"libc.h"
#if defined(__aarch64__)
#include<implement.h>
#include<stringlib.h>
#endif

char**environ=NULL;

#if defined(__aarch64__)
/*
 * The optimized string routines, as the kernel picks them for itself. Every
 * ARMv8 process has Advanced SIMD and loads unaligned normal memory; SVE
 * would mean asking the kernel, so the SIMD forms are taken.
 */
static void user_libc_implement_init(void){
	impl_strcmp=__strcmp_aarch64;
	impl_strncmp=__strncmp_aarch64;
	impl_memcpy=__memcpy_aarch64_simd;
	impl_memmove=__memmove_aarch64_simd;
	impl_memcmp=__memcmp_aarch64;
	impl_memset=__memset_aarch64;
	impl_memzero=__memzero_use_memset;
	impl_strlen=__strlen_aarch64;
	impl_memchr=__memchr_aarch64;
	impl_memrchr=__memrchr_aarch64;
	impl_strcpy=__strcpy_aarch64;
	impl_stpcpy=__stpcpy_aarch64;
	impl_strchr=__strchr_aarch64;
	impl_strrchr=__strrchr_aarch64;
	impl_strchrnul=__strchrnul_aarch64;
	impl_strnlen=__strnlen_aarch64;
}
#endif

int user_libc_start_initialize(void*arg){
	(void)arg;
	#if defined(__aarch64__)
	user_libc_implement_init();
	#endif
	check_linux();
	__pthread_initialize();
	return 0;
}

int user_libc_start_finialize(void*arg){
	(void)arg;
	return 0;
}
