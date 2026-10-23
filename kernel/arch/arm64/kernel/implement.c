#define TAG "implement"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<implement.h>
#include<kernel/core/feature.h>
#include<stringlib.h>

static bool check_ext(const char*id,const char*name){
	if(!cpu_feature_is_available_by_id(id))return false;
	log_debug("extension %s enabled",name);
	return true;
}

void libc_implement_init_aarch64(void){
	static bool done;
	/* impl_memcpy starts out at the fallback, so it cannot say whether this ran. */
	if(done)return;
	done=true;
	bool sve=check_ext("sve","ARM SVE (Scalable Vector Extension)");
	bool unaligned=check_ext("unaligned","Unaligned memory access");
	bool advsimd=check_ext("advsimd","ARM NEON Advance SIMD (Advance Single Instruction Multiple Data)");
	impl_strcmp=__strcmp_aarch64;
	impl_strncmp=__strncmp_aarch64;
	if(unaligned){
		impl_memcpy=__memcpy_aarch64;
		impl_memmove=__memmove_aarch64;
	}
	if(advsimd){
		if(unaligned){
			impl_memcpy=__memcpy_aarch64_simd;
			impl_memmove=__memmove_aarch64_simd;
			impl_memcmp=__memcmp_aarch64;
			impl_memset=__memset_aarch64;
			impl_memzero=__memzero_use_memset;
			impl_strlen=__strlen_aarch64;
		}
		impl_memchr=__memchr_aarch64;
		impl_memrchr=__memrchr_aarch64;
		impl_strcpy=__strcpy_aarch64;
		impl_stpcpy=__stpcpy_aarch64;
		impl_strchr=__strchr_aarch64;
		impl_strrchr=__strrchr_aarch64;
		impl_strchrnul=__strchrnul_aarch64;
		impl_strnlen=__strnlen_aarch64;
	}
	if(sve){
		if(unaligned){
			impl_memcpy=__memcpy_aarch64_sve;
			impl_memmove=__memmove_aarch64_sve;
		}
		impl_memchr=__memchr_aarch64_sve;
		impl_memcmp=__memcmp_aarch64_sve;
		impl_strchr=__strchr_aarch64_sve;
		impl_strrchr=__strrchr_aarch64_sve;
		impl_strchrnul=__strchrnul_aarch64_sve;
		impl_strcmp=__strcmp_aarch64_sve;
		impl_strcpy=__strcpy_aarch64_sve;
		impl_stpcpy=__stpcpy_aarch64_sve;
		impl_strlen=__strlen_aarch64_sve;
		impl_strnlen=__strnlen_aarch64_sve;
		impl_strncmp=__strncmp_aarch64_sve;
	}
}
