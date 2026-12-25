/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_INTERACTION_DISPLAY_BLIT2D_RGA_PRIVATE_H
#define _KERNEL_INTERACTION_DISPLAY_BLIT2D_RGA_PRIVATE_H

#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/display/blit2d.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/task/sync.h>
#include<kernel/video/color.h>
#include"rga-hw.h"

#define RGA_MMU_DESC_MAX 512U

struct rockchip_rga{
	device*dev;
	uint8_t*regs;
	clk*aclk;
	clk*hclk;
	clk*sclk;
	reset_control*core_reset;
	reset_control*axi_reset;
	reset_control*ahb_reset;
	unsigned irq;
	bool irq_registered;
	bool clocks_on;
	mutex job_lock;
	completion job_done;
	bool job_error;
	uint32_t*cmdbuf;
	uintn_t cmdbuf_phys;
	rga_dma_desc*src_desc;
	rga_dma_desc*dst_desc;
	uintn_t src_desc_phys;
	uintn_t dst_desc_phys;
	bool ready;
	spinlock irq_lock;
	bool active;                    /* a job's interrupt is awaited (irq_lock) */
	unsigned users;                 /* operations a removal waits for */
	wait_queue idle;
};

/* Hold the engine while using it: false once it takes no new work. */
extern bool rockchip_rga_hold(rockchip_rga*rga);
extern void rockchip_rga_put(rockchip_rga*rga);
/* Takes no new work, and returns once the last holder is gone. */
extern void rockchip_rga_drain(rockchip_rga*rga);

#ifdef CONFIG_SELFTEST
extern int(*rga_test_reset_hook)(reset_control*reset);
/* Runs once a job's wait has given up, before the job is taken back. */
extern void(*rga_test_timeout_hook)(rockchip_rga*rga);
extern void(*rga_test_cache_hook)(void(*op)(void*,size_t),const void*addr,size_t len);
extern int rga_test_run(rockchip_rga*rga,const void*src,size_t src_size,void*dst,size_t dst_size);
extern void rga_test_irq(rockchip_rga*rga);
extern int rga_test_tables(rockchip_rga*rga);    /* allocates the job tables and frees them */
#endif

extern rockchip_rga*rockchip_rga_instance(void);
extern bool rockchip_rga_hw_ready(void);
extern int rockchip_rga_hw_fill(
	void*buffer,size_t buffer_size,size_t stride,color_format format,
	uint64_t x,uint64_t y,uint64_t width,uint64_t height,color fill
);
extern int rockchip_rga_hw_copy(
	void*dst,size_t dst_size,size_t dst_stride,color_format format,
	uint64_t dst_x,uint64_t dst_y,
	const void*src,size_t src_size,size_t src_stride,
	uint64_t src_x,uint64_t src_y,uint64_t width,uint64_t height
);

static inline uint32_t rga_read(rockchip_rga*rga,unsigned reg){
	return *(volatile uint32_t*)(rga->regs+reg);
}

static inline void rga_write(rockchip_rga*rga,unsigned reg,uint32_t value){
	*(volatile uint32_t*)(rga->regs+reg)=value;
}

static inline void rga_mod(rockchip_rga*rga,unsigned reg,uint32_t value,uint32_t mask){
	uint32_t temp=rga_read(rga,reg)&~mask;
	rga_write(rga,reg,temp|(value&mask));
}

#endif
