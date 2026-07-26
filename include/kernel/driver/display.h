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
extern int console_populate(void);
#endif
