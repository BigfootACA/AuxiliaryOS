/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_INTERACTION_DISPLAY_BLIT2D_RGA_HW_H
#define _KERNEL_INTERACTION_DISPLAY_BLIT2D_RGA_HW_H

#include<stdint.h>
#include<kernel/video/color.h>

#define RGA_CMDBUF_WORDS 0x20U
#define RGA_TIMEOUT_MS 500U
#define RGA_MIN_WIDTH 34U
#define RGA_MIN_HEIGHT 34U

#define RGA_SYS_CTRL 0x0000U
#define RGA_CMD_CTRL 0x0004U
#define RGA_CMD_BASE 0x0008U
#define RGA_INT 0x0010U
#define RGA_VERSION_INFO 0x0028U

#define RGA_MODE_BASE_REG 0x0100U
#define RGA_MODE_CTRL 0x0100U
#define RGA_SRC_INFO 0x0104U
#define RGA_SRC_Y_RGB_BASE_ADDR 0x0108U
#define RGA_SRC_CB_BASE_ADDR 0x010cU
#define RGA_SRC_CR_BASE_ADDR 0x0110U
#define RGA_SRC1_RGB_BASE_ADDR 0x0114U
#define RGA_SRC_VIR_INFO 0x0118U
#define RGA_SRC_ACT_INFO 0x011cU
#define RGA_SRC_X_FACTOR 0x0120U
#define RGA_SRC_Y_FACTOR 0x0124U
#define RGA_SRC_BG_COLOR 0x0128U
#define RGA_SRC_FG_COLOR 0x012cU
#define RGA_DST_INFO 0x0138U
#define RGA_DST_Y_RGB_BASE_ADDR 0x013cU
#define RGA_DST_CB_BASE_ADDR 0x0140U
#define RGA_DST_CR_BASE_ADDR 0x0144U
#define RGA_DST_VIR_INFO 0x0148U
#define RGA_DST_ACT_INFO 0x014cU
#define RGA_ALPHA_CTRL0 0x0150U
#define RGA_ALPHA_CTRL1 0x0154U
#define RGA_MMU_CTRL1 0x016cU
#define RGA_MMU_SRC_BASE 0x0170U
#define RGA_MMU_SRC1_BASE 0x0174U
#define RGA_MMU_DST_BASE 0x0178U

#define RGA_MODE_RENDER_BITBLT 0U
#define RGA_MODE_RENDER_RECTANGLE_FILL 2U
#define RGA_MODE_BITBLT_MODE_SRC_TO_DST 0U

#define RGA_COLOR_FMT_ABGR8888 0U
#define RGA_COLOR_FMT_XBGR8888 1U
#define RGA_COLOR_FMT_RGB888 2U
#define RGA_COLOR_FMT_BGR565 4U
#define RGA_COLOR_FMT_ABGR1555 5U
#define RGA_COLOR_FMT_ABGR4444 6U

#define RGA_COLOR_NONE_SWAP 0U
#define RGA_COLOR_RB_SWAP 1U
#define RGA_COLOR_ALPHA_SWAP 2U

#define RGA_SRC_ROT_MODE_0_DEGREE 0U
#define RGA_SRC_HSCL_MODE_NO 0U
#define RGA_SRC_VSCL_MODE_NO 0U
#define RGA_DST_CSC_MODE_BYPASS 0U

typedef struct rockchip_rga rockchip_rga;

typedef struct rga_hw_format{
	uint8_t hw_format;
	uint8_t swap;
	uint8_t bytes;
}rga_hw_format;

typedef struct rga_dma_desc{
	uint32_t addr;
}rga_dma_desc;

extern int rga_hw_format_from_color(color_format format,rga_hw_format*result);
extern bool rga_hw_reachable(uintn_t phys,size_t size);
extern int rga_hw_map_contiguous(
	const void*buffer,size_t size,rga_dma_desc*desc,size_t desc_max,size_t*desc_count
);
extern void rga_hw_build_bitblt(
	rockchip_rga*rga,const rga_hw_format*format,
	uint32_t src_base,uint32_t dst_base,
	uint32_t src_stride,uint32_t dst_stride,
	uint32_t width,uint32_t height
);
extern void rga_hw_build_fill(
	rockchip_rga*rga,const rga_hw_format*format,
	uint32_t dst_base,uint32_t dst_stride,
	uint32_t width,uint32_t height,color fill
);
extern int rga_hw_submit(rockchip_rga*rga);

#endif
