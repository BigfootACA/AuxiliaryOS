#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<platform.h>

static u64 delay_ticks(u64 val, u64 freq, u64 units)
{
	u64 ticks = val / units;
	u64 remainder = val % units;
	u64 tail, product;

	if (freq && ticks > UINT64_MAX / freq)
		return UINT64_MAX;
	ticks *= freq;
	/* Callers use units <= 1e9, so the remainder product fits in u64. */
	product = remainder * (freq % units);
	tail = remainder * (freq / units) + product / units;
	tail += product % units != 0;
	if (tail > UINT64_MAX - ticks)
		return UINT64_MAX;
	return ticks + tail;
}

static void tsleep(u64 val, u64 units)
{
	u64 ticks = delay_ticks(val, timer_read_freq(), units);
	u64 start = timer_read_tick();

	while ((u64)(timer_read_tick() - start) < ticks)
		cpu_relax();
}

weak_func void sleep(uint64_t seconds){
	ssleep(seconds);
}

weak_func void ssleep(uint64_t seconds){
	if(unlikely(!timer_is_initialized())){
		msleep(seconds*1000);
		return;
	}
	tsleep(seconds,1);
}

weak_func void msleep(uint64_t milliseconds){
	if(unlikely(!timer_is_initialized())){
		usleep(milliseconds*1000);
		return;
	}
	tsleep(milliseconds,1000);
}

weak_func void usleep(uint64_t microseconds){
	if(unlikely(!timer_is_initialized())){
		nsleep(microseconds*1000);
		return;
	}
	tsleep(microseconds,1000*1000);
}

weak_func void nsleep(uint64_t nanoseconds){
	if(unlikely(!timer_is_initialized())){
		// FIXME
		for(uint64_t i=0;i<nanoseconds;i++)
			cpu_relax();
		return;
	}
	tsleep(nanoseconds,1000*1000*1000);
}
