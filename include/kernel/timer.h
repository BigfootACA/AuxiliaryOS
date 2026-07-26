#ifndef _KERNEL_TIMER_H
#define _KERNEL_TIMER_H
#ifdef __cplusplus
extern "C"{
#endif
#if defined(HAVE_uint64_t)
extern uint64_t timer_read_freq(void);
extern uint64_t timer_read_tick(void);
extern uint64_t timer_read_milliseconds(void);
#endif
#if defined(HAVE_time_t)
extern time_t timer_read_second(void);
#endif
#if defined(HAVE_bool)
#if defined(HAVE_timespec)
extern bool timer_read_timespec(timespec*ts);
#endif
extern bool timer_is_initialized(void);
#endif
#ifdef __cplusplus
}
#endif
#endif
