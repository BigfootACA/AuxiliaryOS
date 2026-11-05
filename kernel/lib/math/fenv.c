/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fenv.h>
#include<stdint.h>

int fesetround(int mode){
	if(mode!=FE_TONEAREST&&mode!=FE_UPWARD&&mode!=FE_DOWNWARD&&mode!=FE_TOWARDZERO)return -1;
#if defined(__aarch64__)
	uint64_t fpcr;
	__asm__ volatile("mrs %0,fpcr":"=r"(fpcr));
	fpcr=(fpcr&~0xc00000ULL)|mode;
	__asm__ volatile("msr fpcr,%0"::"r"(fpcr):"memory");
	return 0;
#elif defined(__arm__)&&defined(__ARM_FP)
	uint32_t fpscr;
	__asm__ volatile("vmrs %0,fpscr":"=r"(fpscr));
	fpscr=(fpscr&~0xc00000U)|mode;
	__asm__ volatile("vmsr fpscr,%0"::"r"(fpscr):"memory");
	return 0;
#else
	return mode?-1:0;
#endif
}
