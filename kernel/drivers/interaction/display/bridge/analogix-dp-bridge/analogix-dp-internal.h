/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _ANALOGIX_DP_INTERNAL_H
#define _ANALOGIX_DP_INTERNAL_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include"../analogix-dp.h"

#define AX_TX_SW_RESET                  0x014U
#define AX_FUNC_EN_1                    0x018U
#define AX_FUNC_EN_2                    0x01cU
#define AX_VIDEO_CTL_1                  0x020U
#define AX_VIDEO_CTL_2                  0x024U
#define AX_VIDEO_CTL_10                 0x044U
#define AX_TOTAL_LINE_L                 0x048U
#define AX_TOTAL_LINE_H                 0x04cU
#define AX_ACTIVE_LINE_L                0x050U
#define AX_ACTIVE_LINE_H                0x054U
#define AX_V_FRONT                      0x058U
#define AX_V_SYNC                       0x05cU
#define AX_V_BACK                       0x060U
#define AX_TOTAL_PIXEL_L                0x064U
#define AX_TOTAL_PIXEL_H                0x068U
#define AX_ACTIVE_PIXEL_L               0x06cU
#define AX_ACTIVE_PIXEL_H               0x070U
#define AX_H_FRONT_L                    0x074U
#define AX_H_FRONT_H                    0x078U
#define AX_H_SYNC_L                     0x07cU
#define AX_H_SYNC_H                     0x080U
#define AX_H_BACK_L                     0x084U
#define AX_H_BACK_H                     0x088U
#define AX_AUX_HW_RETRY                 0x390U
#define AX_COMMON_INT_STA_1             0x3c4U
#define AX_COMMON_INT_STA_2             0x3c8U
#define AX_COMMON_INT_STA_3             0x3ccU
#define AX_COMMON_INT_STA_4             0x3d0U
#define AX_INT_STA                      0x3dcU
#define AX_COMMON_INT_MASK_1            0x3e0U
#define AX_COMMON_INT_MASK_2            0x3e4U
#define AX_COMMON_INT_MASK_3            0x3e8U
#define AX_COMMON_INT_MASK_4            0x3ecU
#define AX_INT_STA_MASK                 0x3f8U
#define AX_INT_CTL                      0x3fcU
#define AX_SYS_CTL_1                    0x600U
#define AX_SYS_CTL_2                    0x604U
#define AX_SYS_CTL_3                    0x608U
#define AX_SYS_CTL_4                    0x60cU
#define AX_LINK_BW_SET                  0x680U
#define AX_LANE_COUNT_SET               0x684U
#define AX_TRAINING_PATTERN             0x688U
#define AX_LANE_TRAINING(n)             (0x68cU+(n)*4U)
#define AX_DEBUG_CTL                    0x6c0U
#define AX_HPD_DEGLITCH_L               0x6c4U
#define AX_HPD_DEGLITCH_H               0x6c8U
#define AX_LINK_DEBUG_CTL               0x6e0U
#define AX_PLL_CTL                      0x71cU
#define AX_PHY_PD                       0x720U
#define AX_PHY_TEST                     0x724U
#define AX_AUX_CH_STA                   0x780U
#define AX_AUX_CH_DEFER                 0x788U
#define AX_AUX_RX_COMM                  0x78cU
#define AX_BUFFER_DATA_CTL              0x790U
#define AX_AUX_CH_CTL_1                 0x794U
#define AX_AUX_ADDR_7_0                 0x798U
#define AX_AUX_ADDR_15_8                0x79cU
#define AX_AUX_ADDR_19_16               0x7a0U
#define AX_AUX_CH_CTL_2                 0x7a4U
#define AX_BUF_DATA(n)                  (0x7c0U+(n)*4U)
#define AX_SOC_GENERAL_CTL              0x800U

#define AX_RESET_DP_TX                  BIT(0)
#define AX_RK_VID_CAP_DISABLE           BIT(6)
#define AX_RK_VID_FIFO_DISABLE          BIT(5)
#define AX_SW_FUNC_DISABLE              BIT(0)
#define AX_SSC_FUNC_DISABLE             BIT(7)
#define AX_AUX_FUNC_DISABLE             BIT(2)
#define AX_SERDES_FIFO_DISABLE          BIT(1)
#define AX_LS_CLK_DISABLE               BIT(0)
#define AX_VIDEO_ENABLE                 BIT(7)
#define AX_VIDEO_8_BPC                  BIT(4)
#define AX_INTERLACED                   BIT(2)
#define AX_VSYNC_NEGATIVE               BIT(1)
#define AX_HSYNC_NEGATIVE               BIT(0)
#define AX_HOTPLUG_CHANGE               BIT(2)
#define AX_HPD_LOST                     BIT(1)
#define AX_PLUG                         BIT(0)
#define AX_INT_HPD                      BIT(6)
#define AX_REPLY_RECEIVED               BIT(1)
#define AX_AUX_ERROR                    BIT(0)
#define AX_HPD_STATUS                   BIT(6)
#define AX_FORCE_HPD                    BIT(5)
#define AX_HPD_CONTROL                  BIT(4)
#define AX_ENHANCED                     BIT(3)
#define AX_SCRAMBLING_DISABLE           BIT(5)
#define AX_PATTERN_1                    1U
#define AX_PATTERN_2                    2U
#define AX_PLL_LOCK                     BIT(4)
#define AX_PLL_POWER_DOWN               BIT(7)
#define AX_AUX_BUSY                     BIT(4)
#define AX_AUX_STATUS_MASK              0xfU
#define AX_AUX_STATUS_TIMEOUT           2U
#define AX_DEFER_ENABLE                 BIT(7)
#define AX_BUFFER_CLEAR                 BIT(7)
#define AX_AUX_NATIVE                   BIT(3)
#define AX_AUX_MOT                      BIT(2)
#define AX_AUX_READ                     BIT(0)
#define AX_AUX_ADDR_ONLY                BIT(1)
#define AX_AUX_ENABLE                   BIT(0)
#define AX_AUX_NATIVE_DEFER             2U
#define AX_AUX_I2C_DEFER                8U
#define AX_PHY_ALL_POWER_DOWN           0xffU

#define DP_DPCD_LINK_BW_SET             0x100U
#define DP_DPCD_TRAINING_PATTERN_SET    0x102U
#define DP_DPCD_TRAINING_LANE0_SET      0x103U
#define DP_DPCD_DOWNSPREAD_CTRL         0x107U
#define DP_DPCD_CODING_SET              0x108U
#define DP_DPCD_LANE_STATUS             0x202U
#define DP_DPCD_SET_POWER               0x600U
#define DP_POWER_D0                     1U
#define DP_POWER_D3                     2U
#define DP_ENHANCED_FRAME               BIT(7)
#define DP_SPREAD_AMP_0_5               BIT(4)
#define DP_ANSI_8B10B                   BIT(0)
#define DP_SCRAMBLING_DISABLE           BIT(5)
#define DP_LANE_CR_DONE                 BIT(0)
#define DP_LANE_EQ_DONE                 BIT(1)
#define DP_LANE_SYMBOL_LOCKED           BIT(2)
#define DP_INTERLANE_ALIGN_DONE         BIT(0)
#define DP_MAX_SWING                    BIT(2)
#define DP_PRE_SHIFT                    3U
#define DP_MAX_PRE                      BIT(5)
#define DP_AUX_I2C_MOT                  BIT(2)

struct analogix_dp{
	device*dev;
	uint8_t*base;
	size_t register_length;
	unsigned irq;
	analogix_dp_plat_data data;
	display_output*output;
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	display_dp_aux aux;
	display_dp_link link;
	mutex aux_lock;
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

extern uint32_t ax_read(const analogix_dp*dp,unsigned reg);
extern void ax_write(analogix_dp*dp,unsigned reg,uint32_t value);
extern void ax_mod(analogix_dp*dp,unsigned reg,uint32_t mask,uint32_t value);
extern uint8_t ax_rate_code(uint32_t rate);
extern void ax_init_hw(analogix_dp*dp);
extern bool ax_irq(unsigned irq,void*arg);
extern int ax_power_on(analogix_dp*dp);
extern void ax_power_off(analogix_dp*dp);
extern int ax_aux_transfer(display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size);
extern int ax_train(analogix_dp*dp);
extern const display_connector_ops ax_connector_ops;

#endif
