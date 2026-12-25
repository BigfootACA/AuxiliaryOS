/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_BLIT2D_QCOM_ROT_HW_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_BLIT2D_QCOM_ROT_HW_H

#include<kernel/video/color.h>

/* The r1 layout (mdss 1.0.7); the probe refuses hardware until its version can be served. */
#define QCOM_ROT_CTL_OP_ROT0		0x1U
#define QCOM_ROT_CTL_FLUSH_CTL		BIT(17)
#define QCOM_ROT_CTL_FLUSH_WB		BIT(16)
#define QCOM_ROT_DMA0_FLUSH		BIT(11)
#define QCOM_ROT_INTR_WB0_DONE		BIT(0)
#define QCOM_ROT_WB_ROT_EN		BIT(6)
#define QCOM_ROT_SSPP_SOLID_FILL	BIT(22)
#define QCOM_ROT_SSPP_PE_OVERRIDE	BIT(31)

#define QCOM_ROT_REG_INTR_EN		0x010U
#define QCOM_ROT_REG_INTR_STATUS	0x014U
#define QCOM_ROT_REG_INTR_CLEAR		0x018U

#define QCOM_ROT_CTL_TOP		0x014U
#define QCOM_ROT_CTL_FLUSH		0x018U
#define QCOM_ROT_CTL_START		0x01cU

#define QCOM_ROT_SSPP_SRC_SIZE		0x000U
#define QCOM_ROT_SSPP_SRC_IMG_SIZE	0x004U
#define QCOM_ROT_SSPP_SRC_XY		0x008U
#define QCOM_ROT_SSPP_OUT_SIZE		0x00cU
#define QCOM_ROT_SSPP_OUT_XY		0x010U
#define QCOM_ROT_SSPP_SRC0_ADDR		0x014U
#define QCOM_ROT_SSPP_SRC_YSTRIDE0	0x024U
#define QCOM_ROT_SSPP_SRC_FORMAT	0x030U
#define QCOM_ROT_SSPP_SRC_UNPACK	0x034U
#define QCOM_ROT_SSPP_SRC_OP_MODE	0x038U
#define QCOM_ROT_SSPP_SRC_CONSTANT	0x03cU

#define QCOM_ROT_WB_DST_FORMAT		0x000U
#define QCOM_ROT_WB_DST_OP_MODE		0x004U
#define QCOM_ROT_WB_DST_PACK		0x008U
#define QCOM_ROT_WB_DST0_ADDR		0x00cU
#define QCOM_ROT_WB_DST_YSTRIDE0	0x01cU
#define QCOM_ROT_WB_DST_WRITE_CFG	0x048U
#define QCOM_ROT_WB_OUT_SIZE		0x074U
#define QCOM_ROT_WB_ALPHA_X_VALUE	0x078U

#define QCOM_ROT_SDM845_CTL0		0x2000U
#define QCOM_ROT_SDM845_SSPP_DMA0	0x25000U
#define QCOM_ROT_SDM845_WB0		0x65000U

#define QCOM_ROT_JOB_TIMEOUT_MS		100U

extern int qcom_rot_hw_copy(
	uint32_t src_addr,size_t src_stride,
	uint32_t dst_addr,size_t dst_stride,
	color_format format,
	uint32_t src_x,uint32_t src_y,
	uint32_t dst_x,uint32_t dst_y,
	uint32_t width,uint32_t height
);
extern int qcom_rot_hw_fill(
	uint32_t dst_addr,size_t dst_stride,color_format format,
	uint32_t x,uint32_t y,uint32_t width,uint32_t height,color fill
);

#endif
