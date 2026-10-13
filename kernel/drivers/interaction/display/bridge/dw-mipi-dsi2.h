/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVER_DW_MIPI_DSI2_H
#define _KERNEL_DRIVER_DW_MIPI_DSI2_H

#include<stdint.h>
#include<stddef.h>
#include<kernel/interaction/display/display.h>

typedef struct dw_mipi_dsi2 dw_mipi_dsi2;

typedef enum dw_mipi_dsi2_phy_type{
	DW_MIPI_DSI2_DPHY,
	DW_MIPI_DSI2_CPHY,
}dw_mipi_dsi2_phy_type;

typedef struct dw_mipi_dsi2_phy_iface{
	unsigned ppi_width;
	dw_mipi_dsi2_phy_type phy_type;
}dw_mipi_dsi2_phy_iface;

typedef struct dw_mipi_dsi2_phy_timing{
	uint32_t data_hs2lp;
	uint32_t data_lp2hs;
}dw_mipi_dsi2_phy_timing;

typedef struct dw_mipi_dsi2_phy_ops{
	int(*init)(void*private);
	void(*exit)(void*private);
	int(*power_on)(void*private);
	void(*power_off)(void*private);
	int(*get_interface)(void*private,dw_mipi_dsi2_phy_iface*iface);
	int(*get_lane_mbps)(void*private,const display_timing*timing,uint32_t mode_flags,unsigned lanes,uint32_t format,unsigned*lane_mbps);
	int(*get_timing)(void*private,unsigned lane_mbps,dw_mipi_dsi2_phy_timing*timing);
}dw_mipi_dsi2_phy_ops;

typedef struct dw_mipi_dsi2_plat_data{
	const char*output_name;
	unsigned max_data_lanes;
	void*private;
	const dw_mipi_dsi2_phy_ops*phy_ops;
	int(*mode_valid)(void*private,const display_timing*timing,uint32_t mode_flags,unsigned lanes,uint32_t format);
	int(*enable)(void*private,const display_timing*timing,uint32_t format);
	void(*disable)(void*private);
	int(*host_attach)(void*private,unsigned lanes,uint32_t format,uint32_t mode_flags);
	void(*host_detach)(void*private);
}dw_mipi_dsi2_plat_data;

extern int dw_mipi_dsi2_bind(
	dw_mipi_dsi2**controller,
	display_output*output,
	device*dev,
	void*registers,
	size_t register_length,
	display_pipeline*pipeline,
	display_plane*plane,
	display_crtc*crtc,
	const dw_mipi_dsi2_plat_data*data
);
extern int dw_mipi_dsi2_unbind(dw_mipi_dsi2*dsi);
extern display_mipi_dsi_host*dw_mipi_dsi2_get_host(dw_mipi_dsi2*dsi);
extern display_bridge*dw_mipi_dsi2_get_bridge(dw_mipi_dsi2*dsi);

#endif
