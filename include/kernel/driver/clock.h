#ifndef _KERNEL_DRIVER_CLOCK_H
#define _KERNEL_DRIVER_CLOCK_H
typedef struct clock_driver clock_driver;
#if defined(HAVE_bool)&&defined(HAVE_device)
typedef int(*clock_enable)(device*dev,uint64_t id);
typedef int(*clock_disable)(device*dev,uint64_t id);
typedef int(*clock_get_rate)(device*dev,uint64_t id,uint64_t*out);
typedef int(*clock_set_rate)(device*dev,uint64_t id,uint64_t in);
typedef const char*(*clock_get_name)(device*dev,uint64_t id);
typedef int(*clock_lookup)(device*dev,const char*name,uint64_t*id);

#if defined(HAVE_driver)
struct clock_driver{
	driver driver;
	clock_enable enable;
	clock_disable disable;
	clock_get_rate get_rate;
	clock_set_rate set_rate;
	clock_get_name get_name;
};
#define HAVE_clock_driver
#endif
#if defined(HAVE_uint64_t)
extern int clock_call_enable(device*dev,uint64_t id);
extern int clock_call_enable_locked(device*dev,uint64_t id);
extern int clock_call_disable(device*dev,uint64_t id);
extern int clock_call_disable_locked(device*dev,uint64_t id);
extern int clock_call_get_rate(device*dev,uint64_t id,uint64_t*out);
extern int clock_call_get_rate_locked(device*dev,uint64_t id,uint64_t*out);
extern int clock_call_set_rate(device*dev,uint64_t id,uint64_t in);
extern int clock_call_set_rate_locked(device*dev,uint64_t id,uint64_t in);
#endif
#endif
#endif
