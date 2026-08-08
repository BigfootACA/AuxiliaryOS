/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Compact DRM/KMS-style display pipeline API.
 */

#ifndef _KERNEL_DRM_H
#define _KERNEL_DRM_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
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
#include<kernel/driver/display.h>

#define DRM_MAX_PLANES 8
#define DRM_MAX_CRTCS 8
#define DRM_MAX_ENCODERS 8
#define DRM_MAX_CONNECTORS 8
#define DRM_MAX_BRIDGES 8
#define DRM_MAX_OUTPUTS 8
#define DRM_MAX_MODES 16

#define DRM_MODE_PHSYNC BIT(0)
#define DRM_MODE_NHSYNC BIT(1)
#define DRM_MODE_PVSYNC BIT(2)
#define DRM_MODE_NVSYNC BIT(3)
#define DRM_MODE_INTERLACE BIT(4)
#define DRM_MODE_PREFERRED BIT(5)

typedef struct drm_device drm_device;
typedef struct drm_mode drm_mode;
typedef struct drm_plane drm_plane;
typedef struct drm_crtc drm_crtc;
typedef struct drm_encoder drm_encoder;
typedef struct drm_connector drm_connector;
typedef struct drm_bridge drm_bridge;
typedef struct drm_output drm_output;
typedef struct drm_plane_ops drm_plane_ops;
typedef struct drm_crtc_ops drm_crtc_ops;
typedef struct drm_encoder_ops drm_encoder_ops;
typedef struct drm_connector_ops drm_connector_ops;
typedef struct drm_bridge_ops drm_bridge_ops;
typedef struct drm_mipi_dsi_host drm_mipi_dsi_host;
typedef struct drm_mipi_dsi_host_ops drm_mipi_dsi_host_ops;
typedef struct drm_dp_aux drm_dp_aux;
typedef struct drm_dp_aux_ops drm_dp_aux_ops;
typedef struct drm_dp_link drm_dp_link;
typedef struct drm_phy_configure_opts_hdmi drm_phy_configure_opts_hdmi;

typedef enum drm_connector_type{
	DRM_CONNECTOR_UNKNOWN,
	DRM_CONNECTOR_VGA,
	DRM_CONNECTOR_DVII,
	DRM_CONNECTOR_DVID,
	DRM_CONNECTOR_HDMIA,
	DRM_CONNECTOR_HDMIB,
	DRM_CONNECTOR_DISPLAYPORT,
	DRM_CONNECTOR_EDP,
	DRM_CONNECTOR_DSI,
}drm_connector_type;

typedef enum drm_connector_status{
	DRM_CONNECTOR_STATUS_UNKNOWN,
	DRM_CONNECTOR_STATUS_CONNECTED,
	DRM_CONNECTOR_STATUS_DISCONNECTED,
}drm_connector_status;

typedef enum drm_encoder_type{
	DRM_ENCODER_NONE,
	DRM_ENCODER_DAC,
	DRM_ENCODER_TMDS,
	DRM_ENCODER_DSI,
	DRM_ENCODER_DP,
}drm_encoder_type;

typedef enum drm_plane_type{
	DRM_PLANE_PRIMARY,
	DRM_PLANE_OVERLAY,
	DRM_PLANE_CURSOR,
}drm_plane_type;

struct drm_mode{
	uint32_t id;
	uint32_t clock_khz;
	uint32_t hdisplay,hsync_start,hsync_end,htotal;
	uint32_t vdisplay,vsync_start,vsync_end,vtotal;
	uint32_t flags;
};

struct drm_plane_ops{
	int(*check)(drm_plane*plane,drm_crtc*crtc,const drm_mode*mode,
		const display_layer_view*layers,size_t layer_count);
	int(*commit)(drm_plane*plane,drm_crtc*crtc,const drm_mode*mode,
		const display_layer_view*layers,size_t layer_count);
	void(*disable)(drm_plane*plane,drm_crtc*crtc);
};

struct drm_crtc_ops{
	int(*mode_valid)(drm_crtc*crtc,const drm_mode*mode);
	int(*atomic_enable)(drm_crtc*crtc,const drm_mode*mode);
	void(*atomic_disable)(drm_crtc*crtc);
	int(*atomic_flush)(drm_crtc*crtc);
};

struct drm_encoder_ops{
	int(*mode_valid)(drm_encoder*encoder,const drm_mode*mode);
	int(*atomic_enable)(drm_encoder*encoder,const drm_mode*mode);
	void(*atomic_disable)(drm_encoder*encoder);
};

struct drm_connector_ops{
	drm_connector_status(*detect)(drm_connector*connector);
	int(*get_modes)(drm_connector*connector,drm_mode*modes,size_t capacity);
	int(*mode_valid)(drm_connector*connector,const drm_mode*mode);
};

struct drm_bridge_ops{
	int(*attach)(drm_bridge*bridge,drm_encoder*encoder);
	int(*mode_valid)(drm_bridge*bridge,const drm_mode*mode);
	int(*atomic_pre_enable)(drm_bridge*bridge,const drm_mode*mode);
	int(*atomic_enable)(drm_bridge*bridge,const drm_mode*mode);
	void(*atomic_disable)(drm_bridge*bridge);
	void(*atomic_post_disable)(drm_bridge*bridge);
};

struct drm_plane{
	drm_device*drm;
	device*dev;
	const char*name;
	const drm_plane_ops*ops;
	drm_plane_type type;
	uint32_t possible_crtcs;
	unsigned max_layers;
	void*private;
};

struct drm_crtc{
	drm_device*drm;
	device*dev;
	const char*name;
	const drm_crtc_ops*ops;
	drm_plane*primary;
	uint32_t possible_encoders;
	unsigned index;
	unsigned channel;
	uint64_t vblank_count;
	bool enabled;
	void*private;
};

struct drm_encoder{
	drm_device*drm;
	device*dev;
	const char*name;
	const drm_encoder_ops*ops;
	drm_encoder_type type;
	uint32_t possible_crtcs;
	unsigned index;
	bool enabled;
	void*private;
};

struct drm_connector{
	drm_device*drm;
	device*dev;
	const char*name;
	const drm_connector_ops*ops;
	drm_connector_type type;
	drm_connector_status status;
	drm_encoder*encoder;
	drm_bridge*bridge;
	unsigned index;
	void*private;
};

struct drm_bridge{
	drm_device*drm;
	device*dev;
	const char*name;
	const drm_bridge_ops*ops;
	drm_bridge*next;
	drm_encoder*encoder;
	void*private;
};

struct drm_device{
	device*dev;
	const char*name;
	spinlock lock;
	drm_plane*planes[DRM_MAX_PLANES];
	drm_crtc*crtcs[DRM_MAX_CRTCS];
	drm_encoder*encoders[DRM_MAX_ENCODERS];
	drm_connector*connectors[DRM_MAX_CONNECTORS];
	drm_bridge*bridges[DRM_MAX_BRIDGES];
	drm_output*outputs[DRM_MAX_OUTPUTS];
	size_t plane_count,crtc_count,encoder_count,connector_count;
	size_t bridge_count,output_count;
	drm_device*next;
	bool registered;
	void*private;
};

/* Keep display first: display core recovers it directly from device::data. */
struct drm_output{
	display_device display;
	drm_device*drm;
	device*dev;
	drm_plane*plane;
	drm_crtc*crtc;
	drm_encoder*encoder;
	drm_connector*connector;
	drm_mode timings[DRM_MAX_MODES];
	display_mode modes[DRM_MAX_MODES];
	size_t mode_count,current_mode;
	void*scanout;
	dma_addr_t scanout_dma;
	size_t scanout_size;
	mutex commit_lock;
	bool active,hardware_composed;
};

extern const display_ops drm_display_ops;
extern const drm_mode drm_default_modes[];
extern const size_t drm_default_mode_count;

extern int drm_device_register(drm_device*drm,device*dev,const char*name);
extern int drm_device_unregister(drm_device*drm);
extern drm_device*drm_device_find(const char*name);
extern int drm_plane_register(drm_device*drm,drm_plane*plane);
extern int drm_crtc_register(drm_device*drm,drm_crtc*crtc);
extern int drm_encoder_register(drm_device*drm,drm_encoder*encoder);
extern int drm_connector_register(drm_device*drm,drm_connector*connector);
extern int drm_bridge_register(drm_device*drm,drm_bridge*bridge);
extern drm_crtc*drm_crtc_find_encoder(drm_device*drm,unsigned encoder_index);
extern drm_plane*drm_plane_find_crtc(drm_device*drm,unsigned crtc_index);
extern void drm_crtc_handle_vblank(drm_crtc*crtc);
extern uint64_t drm_crtc_vblank_count(const drm_crtc*crtc);
extern int drm_bridge_attach(drm_encoder*encoder,drm_bridge*bridge);
extern int drm_output_init(drm_output*output,device*dev,drm_device*drm,
	 drm_plane*plane,drm_crtc*crtc,drm_encoder*encoder,
	 drm_connector*connector,const drm_mode*modes,size_t mode_count);
extern int drm_output_commit_mode(drm_output*output,size_t index);

#define MIPI_DSI_MODE_VIDEO BIT(0)
#define MIPI_DSI_MODE_VIDEO_BURST BIT(1)
#define MIPI_DSI_MODE_VIDEO_SYNC_PULSE BIT(2)
#define MIPI_DSI_MODE_LPM BIT(3)

struct drm_mipi_dsi_host_ops{
	int(*attach)(drm_mipi_dsi_host*host,unsigned lanes,uint32_t format,
		uint32_t mode_flags);
	void(*detach)(drm_mipi_dsi_host*host);
	int(*transfer)(drm_mipi_dsi_host*host,uint8_t channel,uint8_t type,
		const void*tx,size_t tx_len,void*rx,size_t rx_len);
};

struct drm_mipi_dsi_host{
	device*dev;
	const drm_mipi_dsi_host_ops*ops;
	drm_bridge*bridge;
	drm_mipi_dsi_host*next;
	bool registered;
	void*private;
};

extern int drm_mipi_dsi_host_register(drm_mipi_dsi_host*host);
extern int drm_mipi_dsi_host_unregister(drm_mipi_dsi_host*host);
extern drm_mipi_dsi_host*drm_mipi_dsi_host_find(of_node*node);

#define DRM_DP_AUX_NATIVE_WRITE 0x8
#define DRM_DP_AUX_NATIVE_READ 0x9
#define DRM_DP_AUX_I2C_WRITE 0x0
#define DRM_DP_AUX_I2C_READ 0x1

struct drm_dp_aux_ops{
	int(*transfer)(drm_dp_aux*aux,uint8_t request,uint32_t address,
		void*buffer,size_t size);
	int(*configure_link)(drm_dp_aux*aux,uint32_t rate_khz,unsigned lanes,
		bool enhanced_framing);
	int(*enable_stream)(drm_dp_aux*aux,const drm_mode*mode);
	void(*disable_stream)(drm_dp_aux*aux);
};

struct drm_dp_aux{
	device*dev;
	const char*name;
	const drm_dp_aux_ops*ops;
	drm_bridge*bridge;
	drm_dp_aux*next;
	bool registered;
	void*private;
};

struct drm_dp_link{
	uint8_t revision;
	uint32_t max_rate_khz,current_rate_khz;
	unsigned max_lanes,current_lanes;
	bool enhanced_framing,tps3_supported,configured,stream_enabled;
};

struct drm_phy_configure_opts_hdmi{
	uint64_t pixel_clock;
	uint32_t flags;
};

extern int drm_dp_aux_register(drm_dp_aux*aux);
extern int drm_dp_aux_unregister(drm_dp_aux*aux);
extern int drm_dp_aux_transfer(drm_dp_aux*aux,uint8_t request,
	 uint32_t address,void*buffer,size_t size);
extern int drm_dp_dpcd_read(drm_dp_aux*aux,uint32_t address,
	 void*buffer,size_t size);
extern int drm_dp_dpcd_write(drm_dp_aux*aux,uint32_t address,
	 const void*buffer,size_t size);
extern int drm_dp_link_probe(drm_dp_aux*aux,drm_dp_link*link);
extern int drm_dp_link_configure(drm_dp_aux*aux,drm_dp_link*link,
	 uint32_t rate_khz,unsigned lanes);
extern int drm_dp_stream_enable(drm_dp_aux*aux,drm_dp_link*link,
	 const drm_mode*mode);
extern void drm_dp_stream_disable(drm_dp_aux*aux,drm_dp_link*link);

#endif
