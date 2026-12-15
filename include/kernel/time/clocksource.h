#ifndef _KERNEL_CLOCKSOURCE_H
#define _KERNEL_CLOCKSOURCE_H

#include<stdint.h>
#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct clocksource clocksource;

/*
 * Accepted source rates are nonzero up to 1 THz.  The core accumulates cycle
 * deltas into rate-independent nanoseconds, so source and rate changes preserve
 * elapsed time.  timer_read_tick() returns those nanoseconds and
 * timer_read_freq() reports CLOCKSOURCE_TICK_HZ.
 */
#define CLOCKSOURCE_TICK_HZ UINT64_C(1000000000)
#define CLOCKSOURCE_MAX_HZ UINT64_C(1000000000000)
#define CLOCKSOURCE_TIMEBASE_API 1
#define CLOCKSOURCE_CONVERSION_API 1

/*
 * Cycle-to-nanosecond conversion factors.  mult/shift approximate
 * 1e9 * 2^shift / from with a ceiling so integer boundaries never round
 * down.  max_delta bounds the delta over which the fixed-point result
 * equals the exact floor, so crossing the cutoff cannot move time
 * backwards.  Wider deltas use the exact slow path.
 */
typedef struct clocksource_conversion{
	uint64_t mult;
	uint64_t max_delta;
	unsigned shift;
}clocksource_conversion;

/*
 * Whole nanoseconds plus fractional nanoseconds in units of 1/2^conv.shift,
 * at the conversion of frequency.
 */
typedef struct clocksource_timebase{
	uint64_t nanoseconds;
	uint64_t fraction;
	uint64_t frequency;
	clocksource_conversion conv;
}clocksource_timebase;

/*
 * A free-running counter used as the kernel time base.  The read callback
 * returns the hardware counter value; the framework keeps the current raw
 * anchor and exposes rate-independent elapsed nanoseconds through
 * clocksource_elapsed().
 */
struct clocksource{
	const char*name;
	uint64_t(*read)(clocksource*source);
	uint64_t frequency;
	uint32_t rating;
	uint8_t mask_bits;
	uint64_t mask;
	uint64_t anchor;
	uint64_t epoch;
	uint64_t epoch_carry;
	clocksource_conversion conv;
	clocksource*next;
	bool registered;
	/* Architectural source used by firmware and raw counter readers. */
	bool raw_counter;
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
extern uint64_t clocksource_cycle_delta(uint64_t base,uint64_t raw,uint64_t mask);
/*
 * Raw architectural/hardware counter, matching firmware counters (the
 * Linux arch_timer_read_counter() equivalent).  It is independent of the
 * selected clocksource and keeps the hardware counter epoch.  Its rate is
 * the source frequency, not the nanosecond tick rate.
 */
extern uint64_t clocksource_read_counter(void);
extern uint64_t clocksource_counter_frequency(void);
extern void clocksource_calc_mult_shift(clocksource_conversion*conv,
	uint64_t from,uint64_t to,uint64_t max_delta);
extern void clocksource_timebase_init(clocksource_timebase*time,
	uint64_t frequency);
extern void clocksource_timebase_rescale(clocksource_timebase*time,
	uint64_t frequency);
extern void clocksource_timebase_fold(clocksource_timebase*time,
	uint64_t cycles);
extern void clocksource_timebase_add(clocksource_timebase*time,
	const clocksource*source,uint64_t cycles);
extern uint64_t clocksource_timebase_convert(const clocksource_timebase*time,
	uint64_t cycles,uint64_t*fraction);
extern uint64_t clocksource_timebase_nanoseconds(
	const clocksource_timebase*time);

#ifdef __cplusplus
}
#endif
#endif
