#ifndef _KERNEL_CLOCKSOURCE_H
#define _KERNEL_CLOCKSOURCE_H

#include<stdint.h>
#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct clocksource clocksource;

/*
 * A free-running counter used as the kernel time base.  The read callback
 * returns the hardware counter value; the framework keeps the boot origin and
 * exposes elapsed cycles through clocksource_elapsed().
 */
struct clocksource{
	const char*name;
	uint64_t(*read)(clocksource*source);
	uint64_t frequency;
	uint32_t rating;
	uint8_t mask_bits;
	uint64_t mask;
	uint64_t origin;
	uint64_t epoch;
	uint64_t epoch_carry;
	clocksource*next;
	bool registered;
};

extern int clocksource_register(clocksource*source);
extern int clocksource_unregister(clocksource*source);
extern int clocksource_set_frequency(clocksource*source,uint64_t frequency);
extern clocksource*clocksource_get_current(void);
extern uint64_t clocksource_read(void);
extern uint64_t clocksource_elapsed(void);
extern uint64_t clocksource_frequency(void);
extern bool clocksource_is_initialized(void);
extern uint64_t clocksource_wrap_test(uint64_t raw1,uint64_t raw2,uint64_t mask);

#ifdef __cplusplus
}
#endif
#endif
