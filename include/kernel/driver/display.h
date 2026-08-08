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
typedef struct display_layer display_layer;
typedef struct display_layer_state display_layer_state;
typedef struct display_layer_info display_layer_info;
typedef struct display_layer_view display_layer_view;
typedef struct display_device display_device;
typedef struct display_ops display_ops;
typedef struct display_driver display_driver;
typedef struct display_client display_client;
typedef void(*display_layer_storage_changed_fn)(
	display_layer*layer,const void*owner
);

#define DISPLAY_MAX_LAYERS 16
#define DISPLAY_MAX_CLIENTS 16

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

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_int32_t)&&\
	defined(HAVE_int64_t)&&\
	defined(HAVE_uint8_t)
struct display_layer_state{
	int64_t x,y;
	int32_t z;
	uint8_t opacity;
	bool visible;
	/* Ignore any per-pixel alpha channel when composing this surface. */
	bool opaque;
};
#define HAVE_display_layer_state
#endif

#if \
	defined(HAVE_display_layer_state)&&\
	defined(HAVE_color_format)&&\
	defined(HAVE_size_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint64_t)
struct display_layer_info{
	uint32_t id;
	display_layer_state state;
	size_t buffer_size;
	size_t width,height,stride;
	color_format format;
	uint64_t generation,frame;
};
struct display_layer_view{
	display_layer_info info;
	const void*buffer;
};
#define HAVE_display_layer_info
#define HAVE_display_layer_view
#endif

#if \
	defined(HAVE_device)&&\
	defined(HAVE_display_mode)&&\
	defined(HAVE_display_layer_view)&&\
	defined(HAVE_area)
struct display_ops{
	/* Callbacks may log, but must leave hardware unchanged on failure. */
	int(*set_mode)(device*dev,const display_mode*mode);
	/* compose consumes each view buffer directly; the core never stages it. */
	int(*compose)(
		device*dev,const display_layer_view*layers,
		size_t layer_count,const area*dirty
	);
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

#if defined(HAVE_device)&&defined(HAVE_bool)
struct display_client{
	int(*added)(device*dev);
	bool registered;
};
#define HAVE_display_client
#endif

#if defined(HAVE_screen)&&defined(HAVE_device)&&defined(HAVE_display_mode)
struct display_device{
	/* Keep screen first for compatibility with framebuffer console data. */
	screen screen;
	spinlock layer_lock;
	device*dev;
	const display_mode*modes;
	display_layer*layers;
	size_t mode_count;
	size_t current_mode;
	size_t layer_count;
	uint64_t next_layer_sequence;
	bool registered;
	bool layers_managed;
	bool composing;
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
extern bool display_has_hardware_layers(device*dev);

extern int display_layer_create(
	device*dev,display_layer**layer,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format
);
extern int display_layer_create_with_state(
	device*dev,display_layer**layer,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state
);
extern int display_layer_create_owned_with_state(
	device*dev,display_layer**layer,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state,const void*owner
);
/*
 * Register a software-composed primary plane. While it is the only layer its
 * screen aliases the scanout buffer. The fallback buffer preserves the plane
 * while additional layers are composed into the scanout.
 */
extern int display_layer_create_owned_primary(
	device*dev,display_layer**layer,uint32_t id,
	void*fallback,size_t fallback_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state,const void*owner,
	display_layer_storage_changed_fn storage_changed
);
extern int display_layer_destroy(display_layer*layer);
extern int display_layer_destroy_owned(display_layer*layer,const void*owner);
extern size_t display_layer_count(device*dev);
extern screen*display_layer_get_screen(display_layer*layer);
extern screen*display_layer_get_owned_screen(
	display_layer*layer,const void*owner
);
extern int display_layer_get_info(display_layer*layer,display_layer_info*info);
extern int display_layer_set_state(
	display_layer*layer,const display_layer_state*state
);
extern int display_layer_set_owned_state(
	display_layer*layer,const display_layer_state*state,const void*owner
);
extern int display_layer_set_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve
);
extern int display_layer_set_owned_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve,
	const void*owner
);
extern int display_layer_refresh(display_layer*layer);
extern int display_layer_refresh_owned(display_layer*layer,const void*owner);
extern int display_layer_refresh_area(display_layer*layer,const area*dirty);
extern int display_layer_refresh_owned_area(
	display_layer*layer,const area*dirty,const void*owner
);

#if defined(HAVE_display_client)
extern int display_client_register(display_client*client);
#endif

extern int display_software_compose(
	screen*output,const display_layer_view*layers,
	size_t layer_count,const area*dirty
);

#endif

extern int console_populate(void);
#endif
