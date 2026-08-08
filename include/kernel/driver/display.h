#ifndef _KERNEL_DRIVER_DISPLAY_H
#define _KERNEL_DRIVER_DISPLAY_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/dma.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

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

#define DISPLAY_PIPELINE_MAX_PLANES 8
#define DISPLAY_PIPELINE_MAX_CRTCS 8
#define DISPLAY_PIPELINE_MAX_ENCODERS 8
#define DISPLAY_PIPELINE_MAX_CONNECTORS 8
#define DISPLAY_PIPELINE_MAX_BRIDGES 8
#define DISPLAY_PIPELINE_MAX_OUTPUTS 8
#define DISPLAY_MAX_TIMINGS 16

#define DISPLAY_TIMING_PHSYNC BIT(0)
#define DISPLAY_TIMING_NHSYNC BIT(1)
#define DISPLAY_TIMING_PVSYNC BIT(2)
#define DISPLAY_TIMING_NVSYNC BIT(3)
#define DISPLAY_TIMING_INTERLACE BIT(4)
#define DISPLAY_TIMING_PREFERRED BIT(5)

typedef struct display_pipeline display_pipeline;
typedef struct display_timing display_timing;
typedef struct display_plane display_plane;
typedef struct display_crtc display_crtc;
typedef struct display_encoder display_encoder;
typedef struct display_connector display_connector;
typedef struct display_bridge display_bridge;
typedef struct display_output display_output;
typedef struct display_plane_ops display_plane_ops;
typedef struct display_crtc_ops display_crtc_ops;
typedef struct display_encoder_ops display_encoder_ops;
typedef struct display_connector_ops display_connector_ops;
typedef struct display_bridge_ops display_bridge_ops;
typedef struct display_mipi_dsi_host display_mipi_dsi_host;
typedef struct display_mipi_dsi_host_ops display_mipi_dsi_host_ops;
typedef struct display_dp_aux display_dp_aux;
typedef struct display_dp_aux_ops display_dp_aux_ops;
typedef struct display_dp_link display_dp_link;

typedef enum display_connector_type{
	DISPLAY_CONNECTOR_UNKNOWN,
	DISPLAY_CONNECTOR_VGA,
	DISPLAY_CONNECTOR_DVII,
	DISPLAY_CONNECTOR_DVID,
	DISPLAY_CONNECTOR_HDMIA,
	DISPLAY_CONNECTOR_HDMIB,
	DISPLAY_CONNECTOR_DISPLAYPORT,
	DISPLAY_CONNECTOR_EDP,
	DISPLAY_CONNECTOR_DSI,
}display_connector_type;

typedef enum display_connector_status{
	DISPLAY_CONNECTOR_STATUS_UNKNOWN,
	DISPLAY_CONNECTOR_STATUS_CONNECTED,
	DISPLAY_CONNECTOR_STATUS_DISCONNECTED,
}display_connector_status;

typedef enum display_encoder_type{
	DISPLAY_ENCODER_NONE,
	DISPLAY_ENCODER_DAC,
	DISPLAY_ENCODER_TMDS,
	DISPLAY_ENCODER_DSI,
	DISPLAY_ENCODER_DP,
}display_encoder_type;

typedef enum display_plane_type{
	DISPLAY_PLANE_PRIMARY,
	DISPLAY_PLANE_OVERLAY,
	DISPLAY_PLANE_CURSOR,
}display_plane_type;

struct display_timing{
	uint32_t id;
	uint32_t clock_khz;
	uint32_t hdisplay,hsync_start,hsync_end,htotal;
	uint32_t vdisplay,vsync_start,vsync_end,vtotal;
	uint32_t flags;
};

struct display_plane_ops{
	int(*check)(display_plane*plane,display_crtc*crtc,
		const display_timing*timing,const display_layer_view*layers,
		size_t layer_count);
	int(*commit)(display_plane*plane,display_crtc*crtc,
		const display_timing*timing,const display_layer_view*layers,
		size_t layer_count);
	void(*disable)(display_plane*plane,display_crtc*crtc);
};

struct display_crtc_ops{
	int(*mode_valid)(display_crtc*crtc,const display_timing*timing);
	int(*atomic_enable)(display_crtc*crtc,const display_timing*timing);
	void(*atomic_disable)(display_crtc*crtc);
	int(*atomic_flush)(display_crtc*crtc);
};

struct display_encoder_ops{
	int(*mode_valid)(display_encoder*encoder,const display_timing*timing);
	int(*atomic_enable)(display_encoder*encoder,const display_timing*timing);
	void(*atomic_disable)(display_encoder*encoder);
};

struct display_connector_ops{
	display_connector_status(*detect)(display_connector*connector);
	int(*get_modes)(display_connector*connector,display_timing*timings,
		size_t capacity);
	int(*mode_valid)(display_connector*connector,const display_timing*timing);
};

struct display_bridge_ops{
	int(*attach)(display_bridge*bridge,display_encoder*encoder);
	int(*mode_valid)(display_bridge*bridge,const display_timing*timing);
	int(*atomic_pre_enable)(display_bridge*bridge,
		const display_timing*timing);
	int(*atomic_enable)(display_bridge*bridge,const display_timing*timing);
	void(*atomic_disable)(display_bridge*bridge);
	void(*atomic_post_disable)(display_bridge*bridge);
};

struct display_plane{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_plane_ops*ops;
	display_plane_type type;
	uint32_t possible_crtcs;
	unsigned max_layers;
	void*private;
};

struct display_crtc{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_crtc_ops*ops;
	display_plane*primary;
	uint32_t possible_encoders;
	unsigned index,channel;
	uint64_t vblank_count;
	bool enabled;
	void*private;
};

struct display_encoder{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_encoder_ops*ops;
	display_encoder_type type;
	uint32_t possible_crtcs;
	unsigned index;
	bool enabled;
	void*private;
};

struct display_connector{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_connector_ops*ops;
	display_connector_type type;
	display_connector_status status;
	display_encoder*encoder;
	display_bridge*bridge;
	unsigned index;
	void*private;
};

struct display_bridge{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_bridge_ops*ops;
	display_bridge*next;
	display_encoder*encoder;
	void*private;
};

struct display_pipeline{
	device*dev;
	const char*name;
	spinlock lock;
	display_plane*planes[DISPLAY_PIPELINE_MAX_PLANES];
	display_crtc*crtcs[DISPLAY_PIPELINE_MAX_CRTCS];
	display_encoder*encoders[DISPLAY_PIPELINE_MAX_ENCODERS];
	display_connector*connectors[DISPLAY_PIPELINE_MAX_CONNECTORS];
	display_bridge*bridges[DISPLAY_PIPELINE_MAX_BRIDGES];
	display_output*outputs[DISPLAY_PIPELINE_MAX_OUTPUTS];
	size_t plane_count,crtc_count,encoder_count,connector_count;
	size_t bridge_count,output_count;
	bool initialized;
	void*private;
};

/* Keep display first: display core recovers it directly from device::data. */
struct display_output{
	display_device display;
	display_pipeline*pipeline;
	device*dev;
	display_plane*plane;
	display_crtc*crtc;
	display_encoder*encoder;
	display_connector*connector;
	display_timing timings[DISPLAY_MAX_TIMINGS];
	display_mode modes[DISPLAY_MAX_TIMINGS];
	size_t mode_count,current_mode;
	void*scanout;
	dma_addr_t scanout_dma;
	size_t scanout_size;
	mutex commit_lock;
	bool active,hardware_composed;
};

extern const display_ops display_pipeline_ops;
extern const display_timing display_default_timings[];
extern const size_t display_default_timing_count;

extern int display_pipeline_init(display_pipeline*pipeline,device*dev,
	const char*name);
extern int display_plane_register(display_pipeline*pipeline,
	display_plane*plane);
extern int display_crtc_register(display_pipeline*pipeline,display_crtc*crtc);
extern int display_encoder_register(display_pipeline*pipeline,
	display_encoder*encoder);
extern int display_connector_register(display_pipeline*pipeline,
	display_connector*connector);
extern int display_bridge_register(display_pipeline*pipeline,
	display_bridge*bridge);
extern display_crtc*display_crtc_find_encoder(display_pipeline*pipeline,
	unsigned encoder_index);
extern display_plane*display_plane_find_crtc(display_pipeline*pipeline,
	unsigned crtc_index);
extern void display_crtc_handle_vblank(display_crtc*crtc);
extern uint64_t display_crtc_vblank_count(const display_crtc*crtc);
extern int display_bridge_attach(display_encoder*encoder,
	display_bridge*bridge);
extern int display_output_init(display_output*output,device*dev,
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,
	display_encoder*encoder,display_connector*connector,
	const display_timing*timings,size_t timing_count);
extern int display_output_set_timing(display_output*output,size_t index);

#define MIPI_DSI_MODE_VIDEO BIT(0)
#define MIPI_DSI_MODE_VIDEO_BURST BIT(1)
#define MIPI_DSI_MODE_VIDEO_SYNC_PULSE BIT(2)
#define MIPI_DSI_MODE_LPM BIT(3)

struct display_mipi_dsi_host_ops{
	int(*attach)(display_mipi_dsi_host*host,unsigned lanes,uint32_t format,
		uint32_t mode_flags);
	void(*detach)(display_mipi_dsi_host*host);
	int(*transfer)(display_mipi_dsi_host*host,uint8_t channel,uint8_t type,
		const void*tx,size_t tx_len,void*rx,size_t rx_len);
};

struct display_mipi_dsi_host{
	device*dev;
	const display_mipi_dsi_host_ops*ops;
	display_bridge*bridge;
	display_mipi_dsi_host*next;
	bool registered;
	void*private;
};

extern int display_mipi_dsi_host_register(display_mipi_dsi_host*host);
extern int display_mipi_dsi_host_unregister(display_mipi_dsi_host*host);
extern display_mipi_dsi_host*display_mipi_dsi_host_find(of_node*node);

#define DISPLAY_DP_AUX_NATIVE_WRITE 0x8
#define DISPLAY_DP_AUX_NATIVE_READ 0x9
#define DISPLAY_DP_AUX_I2C_WRITE 0x0
#define DISPLAY_DP_AUX_I2C_READ 0x1

struct display_dp_aux_ops{
	int(*transfer)(display_dp_aux*aux,uint8_t request,uint32_t address,
		void*buffer,size_t size);
	int(*configure_link)(display_dp_aux*aux,uint32_t rate_khz,unsigned lanes,
		bool enhanced_framing);
	int(*enable_stream)(display_dp_aux*aux,const display_timing*timing);
	void(*disable_stream)(display_dp_aux*aux);
};

struct display_dp_aux{
	device*dev;
	const char*name;
	const display_dp_aux_ops*ops;
	display_bridge*bridge;
	display_dp_aux*next;
	bool registered;
	void*private;
};

struct display_dp_link{
	uint8_t revision;
	uint32_t max_rate_khz,current_rate_khz;
	unsigned max_lanes,current_lanes;
	bool enhanced_framing,tps3_supported,configured,stream_enabled;
};

extern int display_dp_aux_register(display_dp_aux*aux);
extern int display_dp_aux_unregister(display_dp_aux*aux);
extern int display_dp_aux_transfer(display_dp_aux*aux,uint8_t request,
	uint32_t address,void*buffer,size_t size);
extern int display_dp_dpcd_read(display_dp_aux*aux,uint32_t address,
	void*buffer,size_t size);
extern int display_dp_dpcd_write(display_dp_aux*aux,uint32_t address,
	const void*buffer,size_t size);
extern int display_dp_link_probe(display_dp_aux*aux,display_dp_link*link);
extern int display_dp_link_configure(display_dp_aux*aux,display_dp_link*link,
	uint32_t rate_khz,unsigned lanes);
extern int display_dp_stream_enable(display_dp_aux*aux,display_dp_link*link,
	const display_timing*timing);
extern void display_dp_stream_disable(display_dp_aux*aux,
	display_dp_link*link);

extern int console_populate(void);
#endif
#endif
