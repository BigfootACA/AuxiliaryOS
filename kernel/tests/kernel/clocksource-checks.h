/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SELFTEST_CLOCKSOURCE_CHECKS_H
#define _SELFTEST_CLOCKSOURCE_CHECKS_H
#include<stdbool.h>
#include<stdint.h>

static inline uint64_t clocksource_test_nanoseconds(uint64_t cycles,uint64_t frequency){
	return cycles/frequency*1000000000+(cycles%frequency)*1000000000/frequency;
}

static inline bool clocksource_test_wrap(uint64_t base,uint64_t ns,uint64_t ms){
	uint64_t expected=base+UINT64_C(0x100000000);
	return ns==expected&&ms==expected/1000000;
}

static inline bool clocksource_test_bracket(uint64_t before,uint64_t after,
	uint64_t native_ns,uint64_t quantum){
	return after>=before&&after-before<=native_ns+quantum;
}
#endif
