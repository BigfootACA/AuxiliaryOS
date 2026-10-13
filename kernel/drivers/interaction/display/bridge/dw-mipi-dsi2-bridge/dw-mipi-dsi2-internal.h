/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _DW_MIPI_DSI2_INTERNAL_H
#define _DW_MIPI_DSI2_INTERNAL_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include"../dw-mipi-dsi2.h"
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>

#define DSI2_PWR_UP                    0x000cU
#define DSI2_SOFT_RESET                0x0010U
#define DSI2_MODE_CTRL                 0x0018U
#define DSI2_MODE_STATUS               0x001cU
#define DSI2_CORE_STATUS               0x0020U
#define DSI2_MANUAL_MODE_CFG           0x0024U
#define DSI2_PHY_MODE_CFG              0x0100U
#define DSI2_PHY_CLK_CFG               0x0104U
#define DSI2_PHY_LP2HS_MAN_CFG         0x010cU
#define DSI2_PHY_HS2LP_MAN_CFG         0x0114U
#define DSI2_PHY_IPI_RATIO_MAN_CFG     0x0134U
#define DSI2_PHY_SYS_RATIO_MAN_CFG     0x013cU
#define DSI2_DSI_GENERAL_CFG           0x0200U
#define DSI2_DSI_VCID_CFG              0x0204U
#define DSI2_DSI_VID_TX_CFG            0x020cU
#define DSI2_CRI_TX_HDR                0x02c0U
#define DSI2_CRI_TX_PLD                0x02c4U
#define DSI2_CRI_RX_HDR                0x02c8U
#define DSI2_CRI_RX_PLD                0x02ccU
#define DSI2_IPI_COLOR_MAN_CFG         0x0300U
#define DSI2_IPI_VID_HSA_MAN_CFG       0x0304U
#define DSI2_IPI_VID_HBP_MAN_CFG       0x030cU
#define DSI2_IPI_VID_HACT_MAN_CFG      0x0314U
#define DSI2_IPI_VID_HLINE_MAN_CFG     0x031cU
#define DSI2_IPI_VID_VSA_MAN_CFG       0x0324U
#define DSI2_IPI_VID_VBP_MAN_CFG       0x032cU
#define DSI2_IPI_VID_VACT_MAN_CFG      0x0334U
#define DSI2_IPI_VID_VFP_MAN_CFG       0x033cU
#define DSI2_IPI_PIX_PKT_CFG           0x0344U
#define DSI2_INT_FORCE_CRI             0x0468U

#define DSI2_POWER_UP                  BIT(0)
#define DSI2_SYS_RSTN                  BIT(2)
#define DSI2_PHY_RSTN                  BIT(1)
#define DSI2_IPI_RSTN                  BIT(0)
#define DSI2_CRI_RD_DATA_AVAIL         BIT(18)
#define DSI2_CRI_FIFOS_NOT_EMPTY       BIT(17)
#define DSI2_CRI_BUSY                  BIT(16)
#define DSI2_MANUAL_MODE_EN            BIT(0)
#define DSI2_PPI_WIDTH(v)              (((v)&3U)<<8)
#define DSI2_PHY_LANES(v)              ((((v)-1U)&3U)<<4)
#define DSI2_PHY_TYPE(v)               ((v)&1U)
#define DSI2_PHY_LPTX_CLK_DIV(v)       (((v)&0x1fU)<<8)
#define DSI2_NON_CONTINUOUS_CLK        BIT(0)
#define DSI2_PHY_TIME(v)               ((v)&0x1fffffffU)
#define DSI2_PHY_IPI_RATIO(v)          ((v)&0x3fffffU)
#define DSI2_PHY_SYS_RATIO(v)          ((v)&0x1ffffU)
#define DSI2_BTA_EN                    BIT(1)
#define DSI2_EOTP_TX_EN                BIT(0)
#define DSI2_TX_VCID(v)                ((v)&3U)
#define DSI2_LPDT_DISPLAY_CMD_EN       BIT(20)
#define DSI2_BLK_VFP_HS_EN             BIT(14)
#define DSI2_BLK_VBP_HS_EN             BIT(13)
#define DSI2_BLK_VSA_HS_EN             BIT(12)
#define DSI2_BLK_HFP_HS_EN             BIT(6)
#define DSI2_BLK_HBP_HS_EN             BIT(5)
#define DSI2_BLK_HSA_HS_EN             BIT(4)
#define DSI2_CMD_TX_LP                 BIT(24)
#define DSI2_IPI_DEPTH(v)              (((v)&0xfU)<<4)
#define DSI2_IPI_FORMAT_RGB            0U
#define DSI2_IPI_DEPTH_565             0x02U
#define DSI2_IPI_DEPTH_6               0x03U
#define DSI2_IPI_DEPTH_8               0x05U
#define DSI2_IPI_DEPTH_10              0x06U
#define DSI2_H_TIME(v)                 ((v)&0x3fffffffU)
#define DSI2_V_TIME(v)                 ((v)&0x3ffU)
#define DSI2_VACT(v)                   ((v)&0x3fffU)
#define DSI2_MAX_PIX_PKT(v)            ((v)&0xffffU)

#define DSI2_MODE_IDLE                 0U
#define DSI2_MODE_COMMAND              2U
#define DSI2_MODE_VIDEO                3U
#define DSI2_MODE_DATA_STREAM          4U
#define DSI2_VIDEO_SYNC_PULSES         0U
#define DSI2_VIDEO_SYNC_EVENTS         1U
#define DSI2_VIDEO_BURST               2U
#define DSI2_MODE_TIMEOUT_US           10000U
#define DSI2_CMD_TIMEOUT_US            20000U
#define DSI2_MAX_PACKET                UINT16_MAX

#define MIPI_DSI_RX_ACK_ERROR          0x02U
#define MIPI_DSI_RX_GENERIC_SHORT_1    0x11U
#define MIPI_DSI_RX_GENERIC_SHORT_2    0x12U
#define MIPI_DSI_RX_GENERIC_LONG       0x1aU
#define MIPI_DSI_RX_DCS_LONG           0x1cU
#define MIPI_DSI_RX_DCS_SHORT_1        0x21U
#define MIPI_DSI_RX_DCS_SHORT_2        0x22U
#define MIPI_DSI_NULL_PACKET           0x09U
#define MIPI_DSI_BLANKING_PACKET       0x19U
#define MIPI_DSI_PICTURE_PARAMETER_SET 0x0aU

struct dw_mipi_dsi2{
	device*dev;
	uint8_t*base;
	size_t register_length;
	display_output*output;
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	display_mipi_dsi_host host;
	dw_mipi_dsi2_plat_data data;
	clk*pclk;
	clk*sys_clk;
	reset_control*apb_reset;
	mutex transfer_lock;
	display_timing timing;
	dw_mipi_dsi2_phy_iface iface;
	unsigned lane_mbps;
	unsigned lanes;
	unsigned channel;
	uint32_t format;
	uint32_t mode_flags;
	bool attached;
	bool clocks_on;
	bool platform_enabled;
	bool phy_initialized;
	bool phy_powered;
	bool powered;
	bool host_registered;
	bool encoder_registered;
	bool bridge_registered;
	bool connector_registered;
	bool output_initialized;
};

extern uint32_t dsi2_read(dw_mipi_dsi2*dsi,unsigned reg);
extern void dsi2_write(dw_mipi_dsi2*dsi,unsigned reg,uint32_t value);
extern void dsi2_update(dw_mipi_dsi2*dsi,unsigned reg,uint32_t mask,uint32_t value);
extern int dsi2_wait(dw_mipi_dsi2*dsi,unsigned reg,uint32_t mask,uint32_t expected,unsigned timeout_us);
extern unsigned dsi2_format_bpp(uint32_t format);
extern int dsi2_get_modes(display_connector*connector,display_timing*modes,size_t capacity);
extern display_connector_status dsi2_detect(display_connector*connector);
extern int dsi2_mode_valid_one(dw_mipi_dsi2*dsi,const display_timing*mode);
extern uint64_t dsi2_phy_hs_clock(dw_mipi_dsi2*dsi);
extern const display_mipi_dsi_host_ops dsi2_host_ops;
extern const display_encoder_ops dsi2_encoder_ops;

#endif
