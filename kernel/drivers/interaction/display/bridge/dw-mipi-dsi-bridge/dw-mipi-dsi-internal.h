/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _DW_MIPI_DSI_INTERNAL_H
#define _DW_MIPI_DSI_INTERNAL_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include"../dw-mipi-dsi.h"

#define DSI_VERSION                    0x00U
#define DSI_PWR_UP                     0x04U
#define DSI_CLKMGR_CFG                 0x08U
#define DSI_DPI_VCID                   0x0cU
#define DSI_DPI_COLOR_CODING           0x10U
#define DSI_DPI_CFG_POL                0x14U
#define DSI_DPI_LP_CMD_TIM             0x18U
#define DSI_PCKHDL_CFG                 0x2cU
#define DSI_MODE_CFG                   0x34U
#define DSI_VID_MODE_CFG               0x38U
#define DSI_VID_PKT_SIZE               0x3cU
#define DSI_VID_NUM_CHUNKS             0x40U
#define DSI_VID_NULL_SIZE              0x44U
#define DSI_VID_HSA_TIME               0x48U
#define DSI_VID_HBP_TIME               0x4cU
#define DSI_VID_HLINE_TIME             0x50U
#define DSI_VID_VSA_LINES              0x54U
#define DSI_VID_VBP_LINES              0x58U
#define DSI_VID_VFP_LINES              0x5cU
#define DSI_VID_VACTIVE_LINES          0x60U
#define DSI_CMD_MODE_CFG               0x68U
#define DSI_GEN_HDR                    0x6cU
#define DSI_GEN_PLD_DATA               0x70U
#define DSI_CMD_PKT_STATUS             0x74U
#define DSI_TO_CNT_CFG                 0x78U
#define DSI_BTA_TO_CNT                 0x8cU
#define DSI_LPCLK_CTRL                 0x94U
#define DSI_PHY_TMR_LPCLK_CFG          0x98U
#define DSI_PHY_TMR_CFG                0x9cU
#define DSI_PHY_RSTZ                   0xa0U
#define DSI_PHY_IF_CFG                 0xa4U
#define DSI_PHY_STATUS                 0xb0U
#define DSI_PHY_TST_CTRL0              0xb4U
#define DSI_INT_ST0                    0xbcU
#define DSI_INT_ST1                    0xc0U
#define DSI_INT_MSK0                   0xc4U
#define DSI_INT_MSK1                   0xc8U
#define DSI_PHY_TMR_RD_CFG             0xf4U

#define DSI_HWVER_131                  0x31333100U
#define DSI_VERSION_MASK               0xffffff00U
#define DSI_POWERUP                    BIT(0)
#define DSI_TO_CLK_DIV(v)              (((v)&0xffU)<<8)
#define DSI_ESC_CLK_DIV(v)             ((v)&0xffU)
#define DSI_DPI_LOOSELY18              BIT(8)
#define DSI_DPI_COLOR_16BIT            0U
#define DSI_DPI_COLOR_18BIT_PACKED     3U
#define DSI_DPI_COLOR_18BIT_LOOSE      4U
#define DSI_DPI_COLOR_24BIT            5U
#define DSI_HSYNC_ACTIVE_LOW           BIT(2)
#define DSI_VSYNC_ACTIVE_LOW           BIT(1)
#define DSI_OUTVACT_LPCMD(v)           (((v)&0xffU)<<16)
#define DSI_INVACT_LPCMD(v)            ((v)&0xffU)
#define DSI_CRC_RX_EN                  BIT(4)
#define DSI_ECC_RX_EN                  BIT(3)
#define DSI_BTA_EN                     BIT(2)
#define DSI_EOTP_TX_EN                 BIT(0)
#define DSI_ENABLE_CMD_MODE            BIT(0)
#define DSI_ENABLE_LOW_POWER           (0x3fU<<8)
#define DSI_ENABLE_LOW_POWER_CMD       BIT(15)
#define DSI_VID_MODE_SYNC_PULSES       0U
#define DSI_VID_MODE_SYNC_EVENTS       1U
#define DSI_VID_MODE_BURST             2U
#define DSI_MAX_RD_PKT_SIZE_LP         BIT(24)
#define DSI_DCS_LW_TX_LP               BIT(19)
#define DSI_DCS_SR_0P_TX_LP            BIT(18)
#define DSI_DCS_SW_1P_TX_LP            BIT(17)
#define DSI_DCS_SW_0P_TX_LP            BIT(16)
#define DSI_GEN_LW_TX_LP               BIT(14)
#define DSI_GEN_SR_2P_TX_LP            BIT(13)
#define DSI_GEN_SR_1P_TX_LP            BIT(12)
#define DSI_GEN_SR_0P_TX_LP            BIT(11)
#define DSI_GEN_SW_2P_TX_LP            BIT(10)
#define DSI_GEN_SW_1P_TX_LP            BIT(9)
#define DSI_GEN_SW_0P_TX_LP            BIT(8)
#define DSI_CMD_MODE_ALL_LP (DSI_MAX_RD_PKT_SIZE_LP|DSI_DCS_LW_TX_LP|\
	DSI_DCS_SR_0P_TX_LP|DSI_DCS_SW_1P_TX_LP|DSI_DCS_SW_0P_TX_LP|\
	DSI_GEN_LW_TX_LP|DSI_GEN_SR_2P_TX_LP|DSI_GEN_SR_1P_TX_LP|\
	DSI_GEN_SR_0P_TX_LP|DSI_GEN_SW_2P_TX_LP|DSI_GEN_SW_1P_TX_LP|\
	DSI_GEN_SW_0P_TX_LP)
#define DSI_GEN_RD_CMD_BUSY             BIT(6)
#define DSI_GEN_PLD_R_EMPTY             BIT(4)
#define DSI_GEN_PLD_W_FULL              BIT(3)
#define DSI_GEN_PLD_W_EMPTY             BIT(2)
#define DSI_GEN_CMD_FULL                BIT(1)
#define DSI_GEN_CMD_EMPTY               BIT(0)
#define DSI_PHY_TXREQUESTCLKHS          BIT(0)
#define DSI_AUTO_CLKLANE_CTRL           BIT(1)
#define DSI_PHY_ENFORCEPLL              BIT(3)
#define DSI_PHY_ENABLECLK               BIT(2)
#define DSI_PHY_UNRSTZ                  BIT(1)
#define DSI_PHY_UNSHUTDOWNZ             BIT(0)
#define DSI_PHY_STOP_WAIT(v)            (((v)&0xffU)<<8)
#define DSI_PHY_N_LANES(v)              (((v)-1U)&3U)
#define DSI_PHY_STOP_STATE_CLK          BIT(2)
#define DSI_PHY_LOCK                    BIT(0)
#define DSI_PHY_TESTCLR                 BIT(0)

#define DSI_CMD_TIMEOUT_US              20000U
#define DSI_PHY_TIMEOUT_US              10000U
#define DSI_MAX_PACKET                  UINT16_MAX

#define MIPI_DSI_NULL_PACKET            0x09U
#define MIPI_DSI_BLANKING_PACKET        0x19U
#define MIPI_DSI_GENERIC_LONG_WRITE     0x29U
#define MIPI_DSI_DCS_LONG_WRITE         0x39U
#define MIPI_DSI_PICTURE_PARAMETER_SET  0x0aU

struct dw_mipi_dsi{
	device*dev;
	uint8_t*base;
	size_t register_length;
	display_output*output;
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	display_mipi_dsi_host host;
	dw_mipi_dsi_plat_data data;
	dw_mipi_dsi*master;
	dw_mipi_dsi*slave;
	mutex transfer_lock;
	display_timing timing;
	unsigned lane_mbps;
	unsigned lanes;
	unsigned channel;
	uint32_t format;
	uint32_t mode_flags;
	bool attached;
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

extern uint32_t dw_read(dw_mipi_dsi*dsi,unsigned reg);
extern void dw_write(dw_mipi_dsi*dsi,unsigned reg,uint32_t value);
extern int dw_wait_bits(dw_mipi_dsi*dsi,unsigned reg,uint32_t mask,uint32_t expected,unsigned timeout_us);
extern unsigned dw_format_bpp(uint32_t format);
extern int dw_get_modes(display_connector*connector,display_timing*modes,size_t capacity);
extern display_connector_status dw_detect(display_connector*connector);
extern int dw_mode_valid_one(dw_mipi_dsi*dsi,const display_timing*mode);
extern const display_mipi_dsi_host_ops dw_host_ops;
extern const display_encoder_ops dw_encoder_ops;

#endif
