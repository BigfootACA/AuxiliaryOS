/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVER_DW_MIPI_DSI_H
#define _KERNEL_DRIVER_DW_MIPI_DSI_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/interaction/display/display.h>

typedef struct dw_mipi_dsi dw_mipi_dsi;
typedef struct dw_mipi_dsi_dphy_timing dw_mipi_dsi_dphy_timing;
typedef struct dw_mipi_dsi_phy_ops dw_mipi_dsi_phy_ops;
typedef struct dw_mipi_dsi_plat_data dw_mipi_dsi_plat_data;

struct dw_mipi_dsi_dphy_timing{
	uint16_t data_hs2lp;
	uint16_t data_lp2hs;
	uint16_t clk_hs2lp;
	uint16_t clk_lp2hs;
};

struct dw_mipi_dsi_phy_ops{
	int(*init)(void*private);
	void(*exit)(void*private);
	int(*power_on)(void*private);
	void(*power_off)(void*private);
	int(*get_lane_mbps)(void*private,const display_timing*timing,uint32_t mode_flags,unsigned lanes,uint32_t format,unsigned*lane_mbps);
	int(*get_timing)(void*private,unsigned lane_mbps,dw_mipi_dsi_dphy_timing*timing);
	int(*get_esc_clk_rate)(void*private,unsigned*rate_mhz);
};

struct dw_mipi_dsi_plat_data{
	const char*output_name;
	unsigned max_data_lanes;
	void*private;
	const dw_mipi_dsi_phy_ops*phy_ops;
	int(*mode_valid)(void*private,const display_timing*timing,uint32_t mode_flags,unsigned lanes,uint32_t format);
	int(*enable)(void*private,const display_timing*timing,uint32_t format);
	void(*disable)(void*private);
	int(*host_attach)(void*private,unsigned lanes,uint32_t format,uint32_t mode_flags);
	void(*host_detach)(void*private);
};

extern int dw_mipi_dsi_bind(
	dw_mipi_dsi**controller,
	display_output*output,
	device*dev,
	void*registers,
	size_t register_length,
	display_pipeline*pipeline,
	display_plane*plane,
	display_crtc*crtc,
	const dw_mipi_dsi_plat_data*data
);
extern int dw_mipi_dsi_unbind(dw_mipi_dsi*dsi);
extern int dw_mipi_dsi_set_slave(dw_mipi_dsi*master,dw_mipi_dsi*slave);
extern display_mipi_dsi_host*dw_mipi_dsi_get_host(dw_mipi_dsi*dsi);
extern display_bridge*dw_mipi_dsi_get_bridge(dw_mipi_dsi*dsi);

#endif
