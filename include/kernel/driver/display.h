#ifndef _KERNEL_DRIVER_DISPLAY_H
#define _KERNEL_DRIVER_DISPLAY_H

typedef struct boot_screen boot_screen;
#if \
	defined(HAVE_color_format)&&\
	defined(HAVE_size_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uintn_t)
struct boot_screen{
	uintn_t phys_base;
	size_t phys_len;
	color_format format;
	uint32_t width;
	uint32_t height;
	size_t stride;
};
#endif

typedef struct display_mode display_mode;
typedef struct display_device display_device;
typedef struct display_ops display_ops;
typedef struct display_driver display_driver;

#if \
	defined(HAVE_color_format)&&\
	defined(HAVE_size_t)&&\
	defined(HAVE_uint32_t)
#define DISPLAY_MODE_PREFERRED BIT(0)
struct display_mode{
	uint32_t id;
	uint32_t refresh_millihz;
	size_t width;
	size_t height;
	size_t stride;
	size_t buffer_length;
	color_format format;
	uint32_t flags;
};
#define HAVE_display_mode
#endif

#if defined(HAVE_device)&&defined(HAVE_display_mode)&&defined(HAVE_area)
struct display_ops{
	/* Callbacks may log, but must leave hardware unchanged on failure. */
	int(*set_mode)(device*dev,const display_mode*mode);
	int(*flush)(device*dev,const area*dirty);
};
#define HAVE_display_ops
#endif

#if defined(HAVE_driver)&&defined(HAVE_display_ops)
struct display_driver{
	driver driver;
	const display_ops*ops;
};
#define HAVE_display_driver
#endif

#if defined(HAVE_screen)&&defined(HAVE_device)&&defined(HAVE_display_mode)
struct display_device{
	/* Keep screen first for compatibility with framebuffer console data. */
	screen screen;
	device*dev;
	const display_mode*modes;
	size_t mode_count;
	size_t current_mode;
	bool registered;
};
#define HAVE_display_device

extern int display_mode_required_size(const display_mode*mode,size_t*required);
extern int display_device_init(
	display_device*display,device*dev,
	void*buffer,size_t buffer_length,
	const display_mode*modes,size_t mode_count,size_t current_mode
);
extern screen*display_get_screen(device*dev);
extern size_t display_mode_count(device*dev);
extern int display_mode_get(device*dev,size_t index,display_mode*mode);
extern int display_mode_current(device*dev,size_t*index,display_mode*mode);
extern int display_mode_set(device*dev,size_t index);
extern int display_refresh(device*dev);
extern int display_refresh_area(device*dev,const area*dirty);
#endif

extern int console_populate(void);
#endif
