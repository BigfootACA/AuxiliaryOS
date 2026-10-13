/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_INTERACTION_DISPLAY_BRIDGE_DW_HDMI_QP_BRIDGE_INTERNAL_H
#define _KERNEL_DRIVERS_INTERACTION_DISPLAY_BRIDGE_DW_HDMI_QP_BRIDGE_INTERNAL_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include"../dw-hdmi-qp.h"
#include<kernel/connections/i2c.h>

#define QP_TIMER_BASE_CONFIG0             0x0080U
#define QP_I2CM_FM_SCL_CONFIG0            0x00e4U
#define QP_I2CM_CONTROL0                  0x00ecU
#define QP_I2CM_INTERFACE_CONTROL0        0x00f4U
#define QP_I2CM_ADDR                      0x000ff000U
#define QP_I2CM_SLVADDR                   0x00000fe0U
#define QP_I2CM_WR_MASK                   0x0000001eU
#define QP_I2CM_EXT_READ                  BIT(4)
#define QP_I2CM_FM_READ                   BIT(2)
#define QP_I2CM_FM_WRITE                  BIT(1)
#define QP_I2CM_FM_EN                     BIT(0)
#define QP_I2CM_INTERFACE_CONTROL1        0x00f8U
#define QP_I2CM_SEG_PTR                   0x00007f80U
#define QP_I2CM_SEG_ADDR                  0x0000007fU
#define QP_I2CM_INTERFACE_WRDATA_0_3      0x00fcU
#define QP_I2CM_INTERFACE_RDDATA_0_3      0x010cU
#define QP_VIDEO_INTERFACE_CONFIG0        0x0800U
#define QP_HDCP2LOGIC_CONFIG0             0x08e0U
#define QP_HDCP2_BYPASS                   BIT(0)
#define QP_FRAME_COMPOSER_CONFIG9         0x0864U
#define QP_KEEPOUT_REKEY_CFG              0x00000300U
#define QP_KEEPOUT_REKEY_ALWAYS           (2U<<8)
#define QP_SCRAMB_CONFIG0                 0x0960U
#define QP_LINK_CONFIG0                   0x0968U
#define QP_OPMODE_DVI                     BIT(4)
#define QP_PKTSCHED_PKT_CONFIG1           0x0a9cU
#define QP_PKTSCHED_AVI_FIELDRATE         BIT(12)
#define QP_PKTSCHED_PKT_EN                0x0aa8U
#define QP_PKTSCHED_AVI_TX_EN             BIT(13)
#define QP_PKTSCHED_GCP_TX_EN             BIT(3)
#define QP_PKTSCHED_PKT_CONTROL0          0x0aacU
#define QP_PKT_AVI_CONTENTS0              0x0be0U
#define QP_MAINUNIT_0_INT_MASK_N          0x3014U
#define QP_MAINUNIT_1_INT_STATUS          0x3020U
#define QP_MAINUNIT_1_INT_MASK_N          0x3024U
#define QP_MAINUNIT_1_INT_CLEAR           0x3028U
#define QP_I2CM_NACK_RCVD_IRQ             BIT(2)
#define QP_I2CM_READ_REQUEST_IRQ          BIT(1)
#define QP_I2CM_OP_DONE_IRQ               BIT(0)
#define QP_I2CM_IRQS \
	(QP_I2CM_NACK_RCVD_IRQ|QP_I2CM_READ_REQUEST_IRQ|QP_I2CM_OP_DONE_IRQ)

#define QP_DDC_ADDR                       0x50U
#define QP_DDC_SEGMENT_ADDR               0x30U
#define QP_SCDC_ADDR                      0x54U
#define QP_SCDC_SINK_VERSION              0x01U
#define QP_SCDC_SOURCE_VERSION            0x02U
#define QP_SCDC_TMDS_CONFIG               0x20U
#define QP_SCDC_TMDS_CLOCK_RATIO_40       BIT(1)
#define QP_SCDC_SCRAMBLING_ENABLE         BIT(0)
#define QP_HDMI14_MAX_TMDS_KHZ            340000U

struct dw_hdmi_qp{
	device*dev;
	uint8_t*base;
	size_t register_length;
	unsigned main_irq;
	display_output*output;
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	i2c_adapter ddc;
	dw_hdmi_qp_plat_data data;
	volatile uint32_t i2c_status;
	bool irq_registered;
	bool ddc_registered;
	bool output_initialized;
	bool platform_enabled;
	bool phy_initialized;
	bool phy_powered;
	bool scrambling;
	bool encoder_registered;
	bool bridge_registered;
	bool connector_registered;
};

extern uint32_t qp_read(dw_hdmi_qp*hdmi,unsigned reg);
extern void qp_write(dw_hdmi_qp*hdmi,unsigned reg,uint32_t value);
extern void qp_mod(dw_hdmi_qp*hdmi,unsigned reg,uint32_t mask,uint32_t value);
extern int qp_ddc_read_byte(dw_hdmi_qp*hdmi,uint8_t address,uint8_t reg,uint8_t*value);
extern int qp_ddc_write_byte(dw_hdmi_qp*hdmi,uint8_t address,uint8_t reg,uint8_t value);
extern int qp_get_modes(display_connector*connector,display_timing*modes,size_t capacity);
extern unsigned qp_mode_vic(const display_timing*mode);
extern const i2c_algorithm qp_i2c_algorithm;

#endif
