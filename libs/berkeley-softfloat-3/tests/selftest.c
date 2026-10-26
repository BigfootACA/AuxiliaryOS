// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdint.h>

#include "aeabi.h"

#define SYS_WRITE0 0x04
#define SYS_EXIT 0x18
#define ADP_STOPPED_APPLICATION_EXIT 0x20026

uintptr_t __stack_chk_guard = 0x5a5a5a5a;

static void semihost(uint32_t op, uintptr_t arg)
{
	register uint32_t r0 __asm__("r0") = op;
	register uintptr_t r1 __asm__("r1") = arg;
	__asm__ volatile ("svc #0x123456" : "+r" (r0) : "r" (r1) : "memory");
}

static void stop(void)
{
	semihost(SYS_EXIT, ADP_STOPPED_APPLICATION_EXIT);
	for (;;)
		;
}

void __stack_chk_fail(void)
{
	semihost(SYS_WRITE0, (uintptr_t)"FAIL stack\n");
	stop();
}

static void check(int ok)
{
	if (ok)
		return;
	semihost(SYS_WRITE0, (uintptr_t)"FAIL\n");
	stop();
}

void test_main(void)
{
	uint64_t one = 0x3ff0000000000000ULL;
	uint64_t two = 0x4000000000000000ULL;
	uint64_t three = 0x4008000000000000ULL;
	uint64_t nan = 0x7ff8000000000001ULL;

	check(__aeabi_dadd(one, two) == three);
	check(__aeabi_dmul(two, two) == 0x4010000000000000ULL);
	check(__aeabi_fadd(0x3f800000, 0x40000000) == 0x40400000);
	check(__aeabi_f2d(0x3f800000) == one);
	check(__aeabi_i2d(-3) == 0xc008000000000000ULL);
	check(__aeabi_d2iz(0xbff8000000000000ULL) == -1);

	softfloat_roundingMode = 0;
	softfloat_exceptionFlags = 0;
	check(__aeabi_ddiv(one, three) == 0x3fd5555555555555ULL);
	check((softfloat_exceptionFlags & 1) != 0);

	softfloat_exceptionFlags = 0;
	softfloat_roundingMode = 3;
	check(__aeabi_ddiv(one, three) == 0x3fd5555555555556ULL);
	check((softfloat_exceptionFlags & 1) != 0);
	softfloat_roundingMode = 0;

	softfloat_exceptionFlags = 0;
	check(__aeabi_ddiv(one, 0) == 0x7ff0000000000000ULL);
	check((softfloat_exceptionFlags & 8) != 0);

	softfloat_exceptionFlags = 0;
	check(__aeabi_dadd(nan, one) == nan);
	check(softfloat_exceptionFlags == 0);

	softfloat_exceptionFlags = 0;
	check(__aeabi_dadd(0x7ff0000000000001ULL, one) == nan);
	check((softfloat_exceptionFlags & 16) != 0);

	semihost(SYS_WRITE0, (uintptr_t)"PASS\n");
	stop();
}
