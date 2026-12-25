#include<stddef.h>
#include<errno.h>
#include<pthread.h>
#include<sys/auxv.h>
#include<sys/prctl.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<crc.h>
#include"libc.h"
#if defined(__aarch64__)
#include<implement.h>
#include<stringlib.h>
#endif

char**environ=NULL;

/* The auxiliary vector past the initial environment, which setenv may move away from. */
static uintn_t*libc_auxv;

unsigned long getauxval(unsigned long type){
	if(libc_auxv)for(uintn_t*entry=libc_auxv;entry[0]!=AT_NULL;entry+=2)
		if(entry[0]==type)return entry[1];
	errno=ENOENT;
	return 0;
}

#if defined(__aarch64__)
bool __libc_cpu_has_crc32(void){
	static int has=-1;
	if(has<0)has=(getauxval(AT_HWCAP)&HWCAP_CRC32)!=0;
	return has;
}
#endif

static void libc_find_auxv(uintn_t*stack){
	uintn_t argc,*entry;
	if(!stack)return;
	argc=stack[0];
	// argc, argv and its NULL, then envp up to its NULL
	for(entry=stack+1+argc+1;*entry;entry++);
	libc_auxv=entry+1;
}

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

__attribute__((no_stack_protector)) int user_libc_start_initialize(void*arg){
	libc_find_auxv(arg);
	// ld.so has done this already; a program without it relies on this call
	__libc_stack_guard_init((const void*)getauxval(AT_RANDOM));
	#if defined(__aarch64__)
	user_libc_implement_init();
	#endif
	/* Application launches clear ambient capabilities in libc; service-role
	 * transitions clear them in the kernel. */
	if(getenv("AUXILIARYOS_APPLICATION_ID")&&
		!getenv("AUXILIARYOS_TERMINAL_ADMIN_CHILD"))
		(void)prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_CLEAR_ALL,0,0,0);
	if(getauxval(AT_SECURE)){
		char **from=environ,**to=environ;
		while(from&&*from){
			if(strncmp(*from,"LD_",3))*to++=*from;
			from++;
		}
		if(to)*to=NULL;
	}
	check_linux();
	__pthread_initialize();
	return 0;
}

int user_libc_start_finialize(void*arg){
	(void)arg;
	return 0;
}
