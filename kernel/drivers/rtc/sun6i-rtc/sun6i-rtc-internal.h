/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _SUN6I_RTC_INTERNAL_H
#define _SUN6I_RTC_INTERNAL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/storage/eeprom.h>
#include<kernel/core/irq.h>
#include<kernel/time/rtc.h>

#define SUN6I_LOSC_CTRL                 0x0000U
#define SUN6I_LOSC_CTRL_KEY             (0x16aaU<<16)
#define SUN6I_LOSC_CTRL_AUTO_SWT_BYPASS BIT(15)
#define SUN6I_LOSC_CTRL_ALM_DHMS_ACC    BIT(9)
#define SUN6I_LOSC_CTRL_RTC_HMS_ACC     BIT(8)
#define SUN6I_LOSC_CTRL_RTC_YMD_ACC     BIT(7)
#define SUN6I_LOSC_CTRL_EXT_LOSC_EN     BIT(4)
#define SUN6I_LOSC_CTRL_EXT_OSC         BIT(0)
#define SUN6I_LOSC_CTRL_ACC_MASK \
	(SUN6I_LOSC_CTRL_ALM_DHMS_ACC|SUN6I_LOSC_CTRL_RTC_HMS_ACC| \
	SUN6I_LOSC_CTRL_RTC_YMD_ACC)
#define SUN6I_LOSC_CLK_PRESCAL          0x0008U
#define SUN6I_RTC_YMD                   0x0010U
#define SUN6I_RTC_HMS                   0x0014U
#define SUN6I_ALRM_COUNTER              0x0020U
#define SUN6I_ALRM_COUNTER_HMS          0x0024U
#define SUN6I_ALRM_EN                   0x0028U
#define SUN6I_ALRM_EN_CNT_EN            BIT(0)
#define SUN6I_ALRM_IRQ_EN               0x002cU
#define SUN6I_ALRM_IRQ_EN_CNT_IRQ_EN    BIT(0)
#define SUN6I_ALRM_IRQ_STA              0x0030U
#define SUN6I_ALRM_IRQ_STA_CNT_PENDING  BIT(0)
#define SUN6I_ALRM1_EN                  0x0044U
#define SUN6I_ALRM1_IRQ_EN              0x0048U
#define SUN6I_ALRM1_IRQ_STA             0x004cU
#define SUN6I_ALRM1_IRQ_STA_PENDING     BIT(0)
#define SUN6I_ALARM_CONFIG              0x0050U
#define SUN6I_ALARM_CONFIG_WAKEUP       BIT(0)
#define SUN6I_LOSC_OUT_GATING           0x0060U
#define SUN6I_IOSC_CALIBRATION          0x000cU
#define SUN6I_DCXO_CTRL                 0x0160U
#define SUN6I_GP_DATA                   0x0100U
#define SUN6I_GP_DATA_SIZE              0x20U
#define SUN6I_REQUIRED_SIZE             (SUN6I_GP_DATA+SUN6I_GP_DATA_SIZE)
#define SUN6I_YEAR_MIN                  1970U
#define SUN6I_YEAR_MAX                  2033U
#define SUN6I_LINEAR_DAY_MAX            UINT16_MAX
#define SUN6I_SECONDS_PER_DAY           86400ULL
#define SUN6I_WRITE_WAIT_LOOPS          500U
#define SUN6I_STABLE_READ_LOOPS         1000U

typedef struct sun6i_rtc_variant{
	uint32_t rc_osc_rate;
	uint16_t fixed_prescaler;
	bool has_prescaler;
	bool has_out_clk;
	bool has_losc_en;
	bool has_auto_swt;
	bool linear_day;
	bool modern_clock;
	bool iosc_calibration;
	bool external_oscillator;
	bool rtc_single_parent;
	bool fanout_pll32k;
}sun6i_rtc_variant;

typedef struct sun6i_rtc{
	device*dev;
	uint8_t*base;
	const sun6i_rtc_variant*variant;
	spinlock hw_lock;
	mutex op_lock;
	unsigned irq;
	clk*bus;
	clk*hosc;
	clk*pll32k;
	bool irq_registered;
	bool bus_clock_on;
	bool rtc_registered;
	bool alarm_valid;
	time_t alarm_time;
	eeprom_device eeprom;
	clk*external;
	clk_fixed_rate iosc_fixed;
	clk_hw losc;
	clk_gate out_gate;
	clk_hw*losc_parents[2];
	clk_hw*clocks[3];
	clk_hw*registered_clocks[7];
	unsigned registered_clock_count;
	clk_hw modern_iosc;
	clk_hw modern_iosc32k;
	clk_hw modern_external_gate;
	clk_hw modern_osc32k;
	clk_hw modern_hosc32k;
	clk_hw modern_rtc32k;
	clk_hw modern_fanout;
	clk_hw*modern_osc32k_parents[2];
	clk_hw*modern_rtc32k_parents[2];
	clk_hw*modern_fanout_parents[3];
	unsigned modern_fanout_values[3];
	bool rtc_clock_on;
	clk_provider provider;
	char clock_names[3][64];
	bool provider_registered;
}sun6i_rtc;

header_func uint32_t sun6i_rtc_readl(sun6i_rtc*rtc,unsigned offset){
	return mmio_read32(rtc->base+offset);
}

header_func void sun6i_rtc_writel(sun6i_rtc*rtc,unsigned offset,uint32_t value){
	mmio_write32(rtc->base+offset,value);
}

extern const rtc_ops sun6i_rtc_ops;
extern const eeprom_ops sun6i_rtc_nvmem_ops;
extern uint64_t sun6i_losc_rate(clk_hw*hw,uint64_t parent_rate);
extern void sun6i_rtc_alarm_state(sun6i_rtc*rtc,bool enable);
extern bool sun6i_rtc_alarm_irq(unsigned irq,void*arg);
extern int sun6i_rtc_linear_clock_init(sun6i_rtc*rtc);
extern int sun6i_rtc_linear_clock_enable(sun6i_rtc*rtc);
extern void sun6i_rtc_linear_clock_disable(sun6i_rtc*rtc);
extern void sun6i_rtc_linear_clock_release(sun6i_rtc*rtc);
#ifdef CONFIG_SELFTEST
extern void sun6i_rtc_test_set_clear_hook(void(*hook)(void*),void*priv);
extern void sun6i_rtc_test_set_settle_hook(void(*hook)(void*),void*priv);
#endif

#endif
