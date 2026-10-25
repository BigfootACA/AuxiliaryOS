/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/crypt/simd.h>
#include<kernel/soc/cpu.h>
#if defined(__aarch64__)
#include<arch/arm64/platform.h>
#endif

bool crypto_simd_begin(uint64_t capabilities){
#if defined(__aarch64__)
	if((arm_hwcap()&capabilities)!=capabilities||!sched_can_block())return false;
	cpu_atomic_enter();
	return true;
#else
	(void)capabilities;
	return false;
#endif
}

void crypto_simd_end(void){
#if defined(__aarch64__)
	cpu_atomic_exit();
#endif
}
