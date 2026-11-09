/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_VOP2_ROCKCHIP_VOP2_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_VOP2_ROCKCHIP_VOP2_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/sync.h>
#include"../rockchip.h"

#define VOP2_MAX_VPS 4U
#define VOP2_MAX_REGIONS 4U

#define VOP2_REG_CFG_DONE             0x000U
#define VOP2_VERSION_INFO             0x004U
#define VOP2_SYS_AUTO_GATING_CTRL     0x008U
#define VOP2_DSP_IF_EN                0x028U
#define VOP2_DSP_IF_CTRL              0x02cU
#define VOP2_DSP_IF_POL               0x030U
#define VOP2_OTP_WIN_EN               0x050U
#define VOP2_VP_LINE_FLAG(vp)         (0x070U+(vp)*4U)
#define VOP2_VP_INT_EN(vp)            (0x0a0U+(vp)*0x10U)
#define VOP2_VP_INT_CLR(vp)           (0x0a4U+(vp)*0x10U)
#define VOP2_VP_INT_STATUS(vp)        (0x0a8U+(vp)*0x10U)

#define VOP2_OVL_CTRL                 0x600U
#define VOP2_OVL_LAYER_SEL            0x604U
#define VOP2_OVL_PORT_SEL             0x608U
#define VOP2_VP_BG_MIX_CTRL(vp)       (0x6e0U+(vp)*4U)
#define VOP2_RK3576_OVL_LAYER_SEL(vp) (0x604U+(vp)*0x100U)
#define VOP2_RK3576_OVL_BG_MIX(vp)    (0x670U+(vp)*0x100U)

#define VOP2_VP_BASE(vp)              (0x0c00U+(vp)*0x100U)
#define VOP2_VP_DSP_CTRL              0x000U
#define VOP2_VP_MIPI_CTRL             0x004U
#define VOP2_VP_CLK_CTRL              0x00cU
#define VOP2_VP_DSP_BG                0x02cU
#define VOP2_VP_PRE_SCAN_HTIMING      0x030U
#define VOP2_VP_POST_DSP_HACT_INFO    0x034U
#define VOP2_VP_POST_DSP_VACT_INFO    0x038U
#define VOP2_VP_POST_SCL_FACTOR       0x03cU
#define VOP2_VP_POST_SCL_CTRL         0x040U
#define VOP2_VP_POST_DSP_VACT_F1      0x044U
#define VOP2_VP_DSP_HTOTAL_HS_END     0x048U
#define VOP2_VP_DSP_HACT_ST_END       0x04cU
#define VOP2_VP_DSP_VTOTAL_VS_END     0x050U
#define VOP2_VP_DSP_VACT_ST_END       0x054U
#define VOP2_VP_DSP_VS_ST_END_F1      0x058U
#define VOP2_VP_DSP_VACT_ST_END_F1    0x05cU

#define VOP2_SMART_CTRL0              0x000U
#define VOP2_SMART_CTRL1              0x004U
#define VOP2_SMART_AXI_CTRL           0x008U
#define VOP2_SMART_REGION_CTRL(n)     (0x010U+(n)*0x30U)
#define VOP2_SMART_REGION_MST(n)      (0x014U+(n)*0x30U)
#define VOP2_SMART_REGION_VIR(n)      (0x01cU+(n)*0x30U)
#define VOP2_SMART_REGION_ACT(n)      (0x020U+(n)*0x30U)
#define VOP2_SMART_REGION_DSP(n)      (0x024U+(n)*0x30U)
#define VOP2_SMART_REGION_ST(n)       (0x028U+(n)*0x30U)
#define VOP2_SMART_REGION_SCL(n)      (0x030U+(n)*0x30U)
#define VOP2_SMART_REGION_SCL_FAC(n)  (0x034U+(n)*0x30U)
#define VOP2_RK3576_SMART_PORT_SEL    0x0f4U
#define VOP2_RK3576_SMART_DLY         0x0f8U

#define VOP2_CFG_GLOBAL_EN            BIT(15)
#define VOP2_DSP_STANDBY              BIT(31)
#define VOP2_DSP_INTERLACE            BIT(7)
#define VOP2_DSP_FIELD_POL            BIT(6)
#define VOP2_DSP_P2I                  BIT(5)
#define VOP2_DSP_IF_CFG_DONE          BIT(28)
#define VOP2_AUTO_GATING              BIT(31)
#define VOP2_INT_FS_FIELD             BIT(5)
#define VOP2_INT_DSP_HOLD_VALID       BIT(6)

#define VOP2_GENMASK(high,low) ((uint32_t)BITMASK_SHIFT((high)-(low)+1U,(low)))
#define VOP2_FIELD_PREP(mask,value) ((((uint32_t)(value))<<__builtin_ctz((uint32_t)(mask)))&(uint32_t)(mask))

typedef struct rockchip_vop2_variant{
	const char*name;
	uint32_t version;
	unsigned soc_id;
	unsigned nr_vps;
	uint16_t max_width[VOP2_MAX_VPS];
	uint16_t max_height[VOP2_MAX_VPS];
	uint16_t window_base[VOP2_MAX_VPS];
	uint8_t layer_sel[VOP2_MAX_VPS];
	uint8_t axi_bus[VOP2_MAX_VPS];
	uint8_t axi_yrgb[VOP2_MAX_VPS];
	uint8_t axi_uv[VOP2_MAX_VPS];
	uint8_t bg_delay[VOP2_MAX_VPS];
	bool direct_window_mux;
}rockchip_vop2_variant;

typedef struct rockchip_vop2 rockchip_vop2;

typedef struct vop2_dma_frame{
	struct vop2_dma_frame*next;
	dma_addr_t dma[VOP2_MAX_REGIONS];
	size_t size[VOP2_MAX_REGIONS],count;
	uint64_t retire_after;
}vop2_dma_frame;

typedef struct rockchip_vop2_plane{
	display_plane plane;
	rockchip_vop2*vop;
	unsigned vp_id;
	uint32_t window_base;
	vop2_dma_frame*active,*retired;
	work_struct retire_work;
}rockchip_vop2_plane;

typedef struct rockchip_vop2_vp{
	display_crtc crtc;
	rockchip_vop2*vop;
	clk*dclk;
	display_timing timing;
	rockchip_display_output_if output;
	unsigned output_port;
	unsigned id;
	uint64_t frame;
	completion hold_done;
	bool stopped;
	bool stopping;
	bool clock_on;
}rockchip_vop2_vp;

struct rockchip_vop2{
	display_pipeline pipeline;
	device*dev;
	uint8_t*base;
	const rockchip_vop2_variant*variant;
	clk*aclk;
	clk*hclk;
	rockchip_vop2_plane planes[VOP2_MAX_VPS];
	rockchip_vop2_vp vps[VOP2_MAX_VPS];
	unsigned irq;
	spinlock reg_lock;
	bool clocks_on;
	bool irq_registered;
	bool irq_enabled;
};

extern rockchip_vop2*active_vop2;
extern const display_plane_ops vop2_plane_ops;
extern const display_crtc_ops vop2_crtc_ops;
extern void vop2_plane_release_mappings(rockchip_vop2_plane*plane);
extern void vop2_plane_init_mappings(rockchip_vop2_plane*plane);
extern void vop2_plane_retire_locked(rockchip_vop2_plane*plane);
extern bool vop2_irq(unsigned irq,void*arg);
extern void vop2_setup_overlay(rockchip_vop2*vop);
extern void vop2_put_clocks(rockchip_vop2*vop);
extern int vop2_unregister_pipeline(rockchip_vop2*vop);
extern void vop2_probe_cleanup(rockchip_vop2*vop);

static inline uint32_t vop2_read(rockchip_vop2*vop,unsigned reg){
	return mmio_read32(vop->base+reg);
}

static inline void vop2_write(rockchip_vop2*vop,unsigned reg,uint32_t value){
	mmio_write32(vop->base+reg,value);
}

static inline void vop2_update(rockchip_vop2*vop,unsigned reg,uint32_t mask,uint32_t value){
	vop2_write(vop,reg,(vop2_read(vop,reg)&~mask)|(value&mask));
}

static inline void vop2_cfg_done(rockchip_vop2*vop,unsigned vp){
	uint32_t value=VOP2_CFG_GLOBAL_EN|BIT(vp)|BIT(vp+16U);
	vop2_write(vop,VOP2_REG_CFG_DONE,vop2_read(vop,VOP2_REG_CFG_DONE)|value);
}

#endif
