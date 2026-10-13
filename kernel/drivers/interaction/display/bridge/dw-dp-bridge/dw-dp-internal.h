/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _DW_DP_INTERNAL_H
#define _DW_DP_INTERNAL_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include"../dw-dp.h"

#define DW_DP_CCTL                         0x0200U
#define DP_FORCE_HPD                       BIT(4)
#define DP_ENHANCED_FRAMING                BIT(1)
#define DP_SCRAMBLE_DISABLE                BIT(0)
#define DW_DP_SOFT_RESET_CTRL              0x0204U
#define DP_CONTROLLER_RESET                BIT(0)

#define DW_DP_VSAMPLE_CTRL                 0x0300U
#define DP_PIXEL_MODE_SHIFT                21U
#define DP_PIXEL_MODE_MASK                 (3U<<DP_PIXEL_MODE_SHIFT)
#define DP_VIDEO_MAPPING_SHIFT             16U
#define DP_VIDEO_MAPPING_MASK              (0x1fU<<DP_VIDEO_MAPPING_SHIFT)
#define DP_VIDEO_STREAM_ENABLE             BIT(5)
#define DW_DP_VINPUT_POLARITY_CTRL         0x030cU
#define DP_HSYNC_POSITIVE                  BIT(1)
#define DP_VSYNC_POSITIVE                  BIT(0)
#define DW_DP_VIDEO_CONFIG1                0x0310U
#define DW_DP_VIDEO_CONFIG2                0x0314U
#define DW_DP_VIDEO_CONFIG3                0x0318U
#define DW_DP_VIDEO_CONFIG4                0x031cU
#define DW_DP_VIDEO_CONFIG5                0x0320U
#define DW_DP_VIDEO_MSA1                   0x0324U
#define DW_DP_VIDEO_MSA2                   0x0328U
#define DW_DP_VIDEO_MSA3                   0x032cU
#define DW_DP_VIDEO_HBLANK_INTERVAL        0x0330U

#define DW_DP_PHYIF_CTRL                   0x0a00U
#define DP_PHY_POWER_SHIFT                 17U
#define DP_PHY_POWER_MASK                  (0xfU<<DP_PHY_POWER_SHIFT)
#define DP_PHY_SSC_DISABLE                 BIT(16)
#define DP_PHY_XMIT_SHIFT                  8U
#define DP_PHY_XMIT_MASK                   (0xfU<<DP_PHY_XMIT_SHIFT)
#define DP_PHY_LANES_SHIFT                 6U
#define DP_PHY_LANES_MASK                  (3U<<DP_PHY_LANES_SHIFT)
#define DP_PHY_PATTERN_MASK                0xfU

#define DW_DP_AUX_CMD                      0x0b00U
#define DP_AUX_CMD_SHIFT                   28U
#define DP_AUX_ADDRESS_SHIFT               8U
#define DP_AUX_I2C_ADDR_ONLY               BIT(4)
#define DW_DP_AUX_STATUS                   0x0b04U
#define DP_AUX_TIMEOUT                     BIT(17)
#define DP_AUX_BYTES_SHIFT                 19U
#define DP_AUX_BYTES_MASK                  (0x1fU<<DP_AUX_BYTES_SHIFT)
#define DP_AUX_REPLY_SHIFT                 4U
#define DP_AUX_REPLY_MASK                  (0xfU<<DP_AUX_REPLY_SHIFT)
#define DW_DP_AUX_DATA0                    0x0b08U

#define DW_DP_GENERAL_INTERRUPT            0x0d00U
#define DP_AUX_COMMAND_INVALID             BIT(3)
#define DP_AUX_REPLY_EVENT                 BIT(1)
#define DP_HPD_EVENT                       BIT(0)
#define DW_DP_GENERAL_INTERRUPT_ENABLE     0x0d04U
#define DP_AUX_REPLY_ENABLE                BIT(1)
#define DP_HPD_EVENT_ENABLE                BIT(0)
#define DW_DP_HPD_STATUS                   0x0d08U
#define DP_HPD_STATE_SHIFT                 9U
#define DP_HPD_STATE_MASK                  (7U<<DP_HPD_STATE_SHIFT)
#define DP_HPD_STATE_PLUG                  7U
#define DP_HPD_HOT_UNPLUG                  BIT(2)
#define DP_HPD_HOT_PLUG                    BIT(1)
#define DP_HPD_IRQ                         BIT(0)
#define DW_DP_HPD_INTERRUPT_ENABLE         0x0d0cU
#define DP_HPD_UNPLUG_ENABLE               BIT(2)
#define DP_HPD_PLUG_ENABLE                 BIT(1)
#define DP_HPD_IRQ_ENABLE                  BIT(0)

#define DP_DPCD_LINK_BW_SET                0x100U
#define DP_DPCD_LANE_COUNT_SET             0x101U
#define DP_DPCD_TRAINING_PATTERN_SET       0x102U
#define DP_DPCD_TRAINING_LANE0_SET         0x103U
#define DP_DPCD_DOWNSPREAD_CTRL            0x107U
#define DP_DPCD_CODING_SET                 0x108U
#define DP_DPCD_LINK_RATE_SET              0x115U
#define DP_DPCD_LANE_STATUS                0x202U
#define DP_DPCD_SET_POWER                  0x600U
#define DP_SET_POWER_D0                    1U
#define DP_SET_POWER_D3                    2U
#define DP_LINK_SCRAMBLING_DISABLE         BIT(5)
#define DP_LANE_COUNT_ENHANCED             BIT(7)
#define DP_SPREAD_AMP_0_5                  BIT(4)
#define DP_SET_ANSI_8B10B                  BIT(0)
#define DP_TRAINING_DISABLE                0U
#define DP_TRAINING_PATTERN_1              1U
#define DP_TRAINING_PATTERN_2              2U
#define DP_TRAINING_PATTERN_3              3U
#define DP_TRAINING_PATTERN_4              7U
#define DP_LANE_CR_DONE                    BIT(0)
#define DP_LANE_CHANNEL_EQ_DONE            BIT(1)
#define DP_LANE_SYMBOL_LOCKED              BIT(2)
#define DP_INTERLANE_ALIGN_DONE            BIT(0)
#define DP_TRAIN_MAX_SWING                 BIT(2)
#define DP_TRAIN_PRE_SHIFT                 3U
#define DP_TRAIN_MAX_PRE                   BIT(5)
#define DP_AUX_I2C_MOT                     BIT(2)

#define DP_RGB_8BIT_MAPPING                1U
#define DP_MSA_8_BPC                       BIT(5)
#define DP_AUX_RETRIES                     7U

typedef struct dw_dp_cea_mode{
	uint8_t vic;
	display_timing timing;
}dw_dp_cea_mode;

struct dw_dp{
	device*dev;
	uint8_t*base;
	size_t register_length;
	unsigned irq;
	dw_dp_plat_data data;
	display_output*output;
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	display_dp_aux aux;
	display_dp_link link;
	mutex aux_lock;
	volatile bool aux_done;
	uint32_t selected_rate_khz;
	unsigned selected_lanes;
	bool phy_initialized;
	bool phy_powered;
	bool link_probed;
	bool trained;
	bool irq_registered;
	bool aux_registered;
	bool encoder_registered;
	bool bridge_registered;
	bool connector_registered;
	bool output_initialized;
};

extern uint32_t dp_read(const dw_dp*dp,unsigned reg);
extern void dp_write(dw_dp*dp,unsigned reg,uint32_t value);
extern void dp_mod(dw_dp*dp,unsigned reg,uint32_t mask,uint32_t value);
extern uint8_t dp_link_rate_code(uint32_t rate_khz);
extern bool dw_dp_irq(unsigned irq,void*arg);
extern int dp_power_on(dw_dp*dp);
extern void dp_power_off(dw_dp*dp);
extern int dp_aux_transfer(display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size);
extern int dp_train_link(dw_dp*dp);
extern int dp_sink_configure(dw_dp*dp,bool enhanced);
extern const display_dp_aux_ops dw_dp_aux_ops;
extern const display_encoder_ops dw_dp_encoder_ops;
extern const display_bridge_ops dw_dp_bridge_ops;
extern const display_connector_ops dw_dp_connector_ops;

#endif
