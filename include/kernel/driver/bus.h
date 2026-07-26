#ifndef _KERNEL_DRIVER_BUS_H
#define _KERNEL_DRIVER_BUS_H
typedef struct bus_driver bus_driver;
#if defined(HAVE_bool)&&defined(HAVE_device)
typedef int(*bus_translate)(device*dev,uint64_t input,uint64_t*output);

#if defined(HAVE_driver)
struct bus_driver{
	driver driver;
	bus_translate translate;
};
#define HAVE_bus_driver
#endif

extern device*device_find_bus(device*dev);
extern device*device_find_bus_locked(device*dev);
extern int bus_call_translate(device*dev,uint64_t input,uint64_t*output);
extern int bus_call_translate_locked(device*dev,uint64_t input,uint64_t*output);
#endif
#endif
