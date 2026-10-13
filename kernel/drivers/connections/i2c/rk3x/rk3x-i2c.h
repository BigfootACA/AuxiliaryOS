/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_CONNECTIONS_I2C_RK3X_H
#define _KERNEL_DRIVERS_CONNECTIONS_I2C_RK3X_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/core/regmap.h>
#include<kernel/connections/i2c.h>
#include<platform.h>

#define RK_I2C_CON             0x000U
#define RK_I2C_CLKDIV          0x004U
#define RK_I2C_MRXADDR         0x008U
#define RK_I2C_MRXRADDR        0x00cU
#define RK_I2C_MTXCNT          0x010U
#define RK_I2C_MRXCNT          0x014U
#define RK_I2C_IEN             0x018U
#define RK_I2C_IPD             0x01cU
#define RK_I2C_TXBUFFER        0x100U
#define RK_I2C_RXBUFFER        0x200U

#define RK_I2C_CON_EN          BIT(0)
#define RK_I2C_CON_MODE(v)     ((uint32_t)(v)<<1)
#define RK_I2C_CON_MODE_MASK   (BIT(1)|BIT(2))
#define RK_I2C_CON_START       BIT(3)
#define RK_I2C_CON_STOP        BIT(4)
#define RK_I2C_CON_LASTACK     BIT(5)
#define RK_I2C_CON_ACTACK      BIT(6)
#define RK_I2C_CON_TUNING_MASK (0xffU<<8)
#define RK_I2C_CON_SDA_CFG(v)  ((uint32_t)(v)<<8)
#define RK_I2C_CON_STA_CFG(v)  ((uint32_t)(v)<<12)
#define RK_I2C_CON_STO_CFG(v)  ((uint32_t)(v)<<14)

#define RK_I2C_ADDR_VALID(n)   BIT(24U+(n))

#define RK_I2C_INT_BTF         BIT(0)
#define RK_I2C_INT_BRF         BIT(1)
#define RK_I2C_INT_MBTF        BIT(2)
#define RK_I2C_INT_MBRF        BIT(3)
#define RK_I2C_INT_START       BIT(4)
#define RK_I2C_INT_STOP        BIT(5)
#define RK_I2C_INT_NAKRCV      BIT(6)
#define RK_I2C_INT_ALL         0x7fU

#define RK_I2C_CHUNK           32U
#define RK_I2C_TIMEOUT_MS      1000U
#define RK_I2C_POLL_SPINS      4000000U

typedef enum rk_i2c_mode{
	RK_I2C_MODE_TX=0,
	RK_I2C_MODE_REGISTER_TX=1,
	RK_I2C_MODE_RX=2,
}rk_i2c_mode;

typedef enum rk_i2c_state{
	RK_I2C_IDLE,
	RK_I2C_START,
	RK_I2C_READ,
	RK_I2C_WRITE,
	RK_I2C_STOP,
}rk_i2c_state;

typedef struct rk_i2c_soc_data{
	int grf_offset;
	bool timing_v1;
	bool rv1126_grf;
}rk_i2c_soc_data;

typedef struct rk_i2c_spec{
	uint32_t min_low_ns;
	uint32_t min_high_ns;
	uint32_t min_setup_start_ns;
	uint32_t max_data_hold_ns;
	uint32_t min_data_setup_ns;
	uint32_t min_setup_stop_ns;
}rk_i2c_spec;

typedef struct rk_i2c_timings{
	uint32_t bus_hz;
	uint32_t scl_rise_ns;
	uint32_t scl_fall_ns;
	uint32_t sda_fall_ns;
}rk_i2c_timings;

typedef struct rk_i2c_calced{
	uint32_t div_low;
	uint32_t div_high;
	uint32_t tuning;
}rk_i2c_calced;

typedef struct rk_i2c{
	device*dev;
	uint8_t*base;
	const rk_i2c_soc_data*soc;
	clk*clock;
	clk*pclk;
	rk_i2c_timings timings;
	spinlock state_lock;
	completion complete;
	i2c_adapter adapter;
	i2c_msg*msg;
	size_t processed;
	uint8_t address;
	rk_i2c_mode mode;
	rk_i2c_state state;
	int error;
	unsigned irq;
	irq_type irq_type;
	bool busy;
	bool last_group;
	bool irq_claimed;
	bool irq_armed;
	bool clock_enabled;
	bool pclk_enabled;
}rk_i2c;

static inline uint32_t rk_i2c_read(rk_i2c*d,unsigned reg){
	return mmio_read32(d->base+reg);
}

static inline void rk_i2c_write(rk_i2c*d,unsigned reg,uint32_t value){
	mmio_write32(d->base+reg,value);
}

extern void rk_i2c_parse_timings(rk_i2c*d);
extern int rk_i2c_program_timings(rk_i2c*d);
extern void rk_i2c_clean_pending(rk_i2c*d);
extern bool rk_i2c_irq_handler(unsigned irq,void*arg);
extern const i2c_algorithm rk_i2c_algorithm;

#endif
