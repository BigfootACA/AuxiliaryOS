#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<platform.h>

static void tsleep(uint64_t val,uint64_t f){
	uint64_t freq=MAX(timer_read_freq()/f,1);
	uint64_t start=timer_read_tick();
	uint64_t end=start+(val*freq);
	while(end>timer_read_tick())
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
