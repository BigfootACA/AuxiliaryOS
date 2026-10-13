/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_VOP_ROCKCHIP_VOP_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_ROCKCHIP_VOP_ROCKCHIP_VOP_H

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
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/core/irq.h>
#include<kernel/soc/reset.h>
#include<kernel/time/timer.h>
#include"../rockchip.h"

#define RK_VOP_MAX_DEVICES 2U
#define RK_VOP_MAX_WINDOWS 4U
#define RK_VOP_MAX_RETIRED (RK_VOP_MAX_WINDOWS*2U)

#define RK_GENMASK(high,low) ((uint32_t)BITMASK_SHIFT((high)-(low)+1U,(low)))

typedef struct rockchip_vop_reg{
	uint16_t offset;
	uint32_t mask;
	uint8_t shift;
	bool write_mask;
}rockchip_vop_reg;

typedef struct rockchip_vop_window{
	uint16_t base;
	rockchip_vop_reg enable;
	rockchip_vop_reg gate;
	rockchip_vop_reg format;
	rockchip_vop_reg rb_swap;
	rockchip_vop_reg act_info;
	rockchip_vop_reg dsp_info;
	rockchip_vop_reg dsp_st;
	rockchip_vop_reg yrgb_mst;
	rockchip_vop_reg yrgb_vir;
	rockchip_vop_reg scale_yrgb;
	rockchip_vop_reg channel;
}rockchip_vop_window;

typedef struct rockchip_vop_irq_data{
	rockchip_vop_reg status;
	rockchip_vop_reg enable;
	rockchip_vop_reg clear;
	uint32_t frame_start;
	uint32_t dsp_hold;
}rockchip_vop_irq_data;

typedef struct rockchip_vop_variant{
	const char*name;
	uint16_t version;
	uint16_t version_offset;
	uint16_t max_width;
	uint16_t max_height;
	uint16_t resource_length;
	uint8_t windows;
	uint8_t pipe_id;
	bool rgb10;
	const rockchip_vop_window*window_data;
	rockchip_vop_reg cfg_done;
	rockchip_vop_reg standby;
	rockchip_vop_reg global_regdone;
	rockchip_vop_reg out_mode;
	rockchip_vop_reg htotal_pw;
	rockchip_vop_reg hact_st_end;
	rockchip_vop_reg hpost_st_end;
	rockchip_vop_reg vtotal_pw;
	rockchip_vop_reg vact_st_end;
	rockchip_vop_reg vpost_st_end;
	rockchip_vop_reg output_enable[ROCKCHIP_DISPLAY_OUTPUT_DSI+1U];
	rockchip_vop_reg output_pin_pol[ROCKCHIP_DISPLAY_OUTPUT_DSI+1U];
	rockchip_vop_reg output_dclk_pol[ROCKCHIP_DISPLAY_OUTPUT_DSI+1U];
	rockchip_vop_irq_data irq;
}rockchip_vop_variant;

typedef struct rockchip_vop rockchip_vop;

typedef struct rockchip_vop_plane{
	display_plane plane;
	rockchip_vop*vop;
	dma_addr_t active_dma[RK_VOP_MAX_WINDOWS];
	size_t active_size[RK_VOP_MAX_WINDOWS];
	size_t active_count;
	dma_addr_t retired_dma[RK_VOP_MAX_RETIRED];
	size_t retired_size[RK_VOP_MAX_RETIRED];
	size_t retired_count;
	uint64_t retire_vblank;
}rockchip_vop_plane;

struct rockchip_vop{
	device*dev;
	uint8_t*base;
	const rockchip_vop_variant*variant;
	rockchip_vop_plane primary;
	display_crtc crtc;
	clk*aclk;
	clk*hclk;
	clk*dclk;
	reset_control*ahb_reset;
	reset_control*dclk_reset;
	rockchip_display_output_if output;
	display_timing timing;
	uint8_t pipe_id;
	unsigned output_port;
	unsigned irq;
	spinlock reg_lock;
	bool core_clocks_on;
	bool dclk_on;
	bool irq_registered;
	bool ahb_deasserted;
	bool dclk_deasserted;
	volatile bool hold_seen;
};

extern display_pipeline rockchip_vop_legacy_pipeline;
extern rockchip_vop*rockchip_vop_instances[RK_VOP_MAX_DEVICES];
extern size_t rockchip_vop_instance_count;

static inline uint32_t vop_read(rockchip_vop*vop,unsigned reg){
	return mmio_read32(vop->base+reg);
}

static inline void vop_write(rockchip_vop*vop,unsigned reg,uint32_t value){
	mmio_write32(vop->base+reg,value);
}

static inline void vop_update(rockchip_vop*vop,unsigned reg,uint32_t mask,uint32_t value){
	vop_write(vop,reg,(vop_read(vop,reg)&~mask)|(value&mask));
}

extern uint32_t vop_field_read(rockchip_vop*vop,const rockchip_vop_reg*field);
extern void vop_field_write(rockchip_vop*vop,const rockchip_vop_reg*field,uint32_t value);
extern void vop_cfg_done(rockchip_vop*vop);
extern bool vop_pipeline_busy_for(rockchip_vop*vop);
extern void vop_unmap_all(rockchip_vop*vop);
extern void vop_disable_windows(rockchip_vop*vop);
extern const display_plane_ops vop_plane_ops;
extern const display_crtc_ops vop_crtc_ops;
extern bool vop_irq(unsigned irq,void*arg);
extern int vop_pulse_reset(reset_control*reset,bool*deasserted);
extern void vop_put_resources(rockchip_vop*vop);
extern int vop_get_resources(rockchip_vop*vop);
extern const rockchip_vop_variant rk3036_vop_variant;
extern const rockchip_vop_variant rk3126_vop_variant;
extern const rockchip_vop_variant px30_vop_big_variant;
extern const rockchip_vop_variant px30_vop_lit_variant;
extern const rockchip_vop_variant rk3066_vop_variant;
extern const rockchip_vop_variant rk3188_vop_variant;
extern const rockchip_vop_variant rk3288_vop_variant;
extern const rockchip_vop_variant rk3368_vop_variant;
extern const rockchip_vop_variant rk3366_vop_variant;
extern const rockchip_vop_variant rk3399_vop_big_variant;
extern const rockchip_vop_variant rk3399_vop_lit_variant;
extern const rockchip_vop_variant rk3228_vop_variant;
extern const rockchip_vop_variant rk3328_vop_variant;
extern const rockchip_vop_variant rk3506_vop_variant;
extern const rockchip_vop_variant rv1126_vop_variant;
extern const of_match rockchip_vop_of_match[];

#endif
