/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm legacy QUP (BLSP) common resources and state machine.
 */

#ifndef INCLUDE_KERNEL_SOC_QCOM_QUP_H
#define INCLUDE_KERNEL_SOC_QCOM_QUP_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#ifdef __cplusplus
extern "C"{
#endif

#define QUP_STATE_MASK       3U
#define QUP_STATE_VALID      BIT(2)
#define QUP_RESET_STATE      0U
#define QUP_RUN_STATE        1U
#define QUP_PAUSE_STATE      3U

#define QUP_OUTPUT_BLOCK(v)  ((v)&0x3U)
#define QUP_OUTPUT_FIFO(v)   (((v)>>2)&0x7U)
#define QUP_INPUT_BLOCK(v)   (((v)>>5)&0x3U)
#define QUP_INPUT_FIFO(v)    (((v)>>7)&0x7U)

/* Register offsets shared by the legacy QUP I2C and SPI cores. */
typedef struct qup_regs{
	unsigned config;
	unsigned state;
	unsigned io_mode;
	unsigned sw_reset;
	unsigned operational;
	unsigned error_flags;
	unsigned error_flags_en;
	unsigned operational_mask;
	unsigned hw_version;
}qup_regs;

typedef struct qup_variant{
	const char*name;
	const qup_regs*regs;
	/* Bits per FIFO word; v2 packs one tagged byte into each 8-bit lane. */
	unsigned n_val;
}qup_variant;

extern const qup_regs qup_v2_regs;
extern const qup_variant qup_v2;

typedef struct qup_device{
	device*dev;
	uint8_t*base;
	size_t size;
	const qup_variant*variant;
	clk*core_clk;
	clk*iface_clk;
	icc_path*icc;
	bool clocks_on;
	bool resources;
}qup_device;

typedef struct qup_fifo_geometry{
	unsigned out_block;
	unsigned in_block;
	unsigned out_fifo;
	unsigned in_fifo;
}qup_fifo_geometry;

extern int qup_init(qup_device*qup,device*dev,const qup_variant*variant);
extern int qup_resources_get(qup_device*qup);
extern void qup_resources_put(qup_device*qup);
extern int qup_enable(qup_device*qup);
extern void qup_disable(qup_device*qup);
extern bool qup_register_valid(const qup_device*qup,unsigned reg);
extern uint32_t qup_read(const qup_device*qup,unsigned reg);
extern void qup_write(const qup_device*qup,unsigned reg,uint32_t value);
extern int qup_wait_state(
	qup_device*qup,uint32_t req_state,uint32_t mask,uint64_t deadline_ms
);
extern int qup_wait_valid(qup_device*qup,uint64_t deadline_ms);
extern int qup_set_state(qup_device*qup,uint32_t state,uint64_t deadline_ms);
extern int qup_reset(qup_device*qup,uint64_t deadline_ms);
extern int qup_fifo_decode(const qup_device*qup,qup_fifo_geometry*geometry);
extern int qup_set_bandwidth(qup_device*qup,uint64_t rate_hz,unsigned bus_width);

#ifdef __cplusplus
}
#endif
#endif
