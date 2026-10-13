/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_THERMAL_ROCKCHIP_TSADC_H
#define KERNEL_DRIVERS_THERMAL_ROCKCHIP_TSADC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/storage/eeprom.h>
#include<kernel/sensors/thermal.h>

#define TSADC_MAX_RESETS 3U
#define TSADC_MAX_CHANNELS 7U
#define TSADCV2_USER_CON 0x000U
#define TSADCV2_AUTO_CON 0x004U
#define TSADCV2_INT_EN 0x008U
#define TSADCV2_INT_PD 0x00cU
#define TSADCV3_AUTO_SRC_CON 0x00cU
#define TSADCV3_HT_INT_EN 0x014U
#define TSADCV3_HSHUT_GPIO_INT_EN 0x018U
#define TSADCV3_HSHUT_CRU_INT_EN 0x01cU
#define TSADCV3_INT_PD 0x024U
#define TSADCV3_HSHUT_PD 0x028U
#define TSADCV2_DATA(ch) (0x020U+(ch)*4U)
#define TSADCV2_COMP_INT(ch) (0x030U+(ch)*4U)
#define TSADCV2_COMP_SHUT(ch) (0x040U+(ch)*4U)
#define TSADCV3_DATA(ch) (0x02cU+(ch)*4U)
#define TSADCV3_COMP_INT(ch) (0x06cU+(ch)*4U)
#define TSADCV3_COMP_SHUT(ch) (0x10cU+(ch)*4U)
#define TSADCV2_HIGH_INT_DEBOUNCE 0x060U
#define TSADCV2_HIGH_TSHUT_DEBOUNCE 0x064U
#define TSADCV2_AUTO_PERIOD 0x068U
#define TSADCV2_AUTO_PERIOD_HT 0x06cU
#define TSADCV3_HIGH_INT_DEBOUNCE 0x14cU
#define TSADCV3_HIGH_TSHUT_DEBOUNCE 0x150U
#define TSADCV3_AUTO_PERIOD 0x154U
#define TSADCV3_AUTO_PERIOD_HT 0x158U
#define TSADCV9_Q_MAX 0x210U

#define TSADC_AUTO_EN BIT(0)
#define TSADC_AUTO_EN_MASK BIT(16)
#define TSADC_AUTO_Q_SEL BIT(1)
#define TSADC_AUTO_Q_SEL_MASK BIT(17)
#define TSADC_POLARITY_HIGH BIT(8)
#define TSADC_POLARITY_MASK BIT(24)
#define TSADC_AUTO_SRC_OLD(ch) BIT(4U+(ch))
#define TSADC_AUTO_SRC_NEW(ch) BIT(ch)
#define TSADC_AUTO_SRC_NEW_MASK(ch) BIT(16U+(ch))
#define TSADC_INT_SRC(ch) BIT(ch)
#define TSADC_INT_SRC_MASK(ch) BIT(16U+(ch))
#define TSADC_GPIO_SRC(ch) BIT(4U+(ch))
#define TSADC_CRU_SRC(ch) BIT(8U+(ch))

#define GRF_SARADC_TESTBIT 0x0e644U
#define GRF_TSADC_TESTBIT_L 0x0e648U
#define GRF_TSADC_TESTBIT_H 0x0e64cU
#define PX30_GRF_SOC_CON2 0x0408U
#define RK3528_GRF_TSADC_CON 0x0030U
#define RK3568_GRF_TSADC_CON 0x0600U
#define GRF_SARADC_TESTBIT_ON (0x00010001U<<2)
#define GRF_TSADC_TESTBIT_H_ON (0x00010001U<<2)
#define GRF_TSADC_VCM_EN_L (0x00010001U<<7)
#define GRF_TSADC_VCM_EN_H (0x00010001U<<7)
#define GRF_CON_TSADC_CH_INV (0x00010001U<<1)
#define RK3568_TSADC_TSEN (0x00010001U<<8)
#define RK3568_TSADC_ANA0 0x00010001U
#define RK3568_TSADC_ANA1 (0x00010001U<<1)
#define RK3568_TSADC_ANA2 (0x00010001U<<2)

typedef enum tsadc_sort{
	TSADC_DECREMENT,
	TSADC_INCREMENT,
}tsadc_sort;

typedef enum tsadc_init{
	TSADC_INIT_V2,
	TSADC_INIT_V3,
	TSADC_INIT_V4,
	TSADC_INIT_V7,
	TSADC_INIT_V8,
	TSADC_INIT_V11,
}tsadc_init;

typedef enum tsadc_control_kind{
	TSADC_CONTROL_V2,
	TSADC_CONTROL_V3,
	TSADC_CONTROL_V4,
}tsadc_control_kind;

typedef enum tsadc_irq{
	TSADC_IRQ_V2,
	TSADC_IRQ_V3,
	TSADC_IRQ_V4,
}tsadc_irq;

typedef struct tsadc_point{
	uint32_t code;
	int temperature;
}tsadc_point;

typedef struct tsadc_table{
	const tsadc_point*points;
	unsigned count;
	uint32_t mask;
	tsadc_sort sort;
}tsadc_table;

typedef struct tsadc_variant{
	uint8_t channel_offset;
	uint8_t channels;
	bool grf_required;
	bool new_layout;
	uint8_t default_mode;
	uint8_t default_polarity;
	int default_tshut;
	tsadc_init init;
	tsadc_control_kind control;
	tsadc_irq irq;
	int trim_slope;
	tsadc_table table;
}tsadc_variant;

typedef struct rockchip_tsadc{
	device*dev;
	uint8_t*base;
	const tsadc_variant*variant;
	clk*clock;
	clk*pclk;
	reset_control*resets[TSADC_MAX_RESETS];
	unsigned reset_count;
	unsigned irq;
	regmap*grf;
	int tshut_temp;
	int trim_base;
	int trim_base_frac;
	int trim_temp[TSADC_MAX_CHANNELS];
	uint8_t tshut_mode;
	uint8_t tshut_polarity;
	thermal_device thermal;
	bool clock_on;
	bool pclk_on;
	bool irq_registered;
	bool control_enabled;
}rockchip_tsadc;

extern const tsadc_variant px30_data;
extern const tsadc_variant rv1108_data;
extern const tsadc_variant rk3228_data;
extern const tsadc_variant rk3288_data;
extern const tsadc_variant rk3328_data;
extern const tsadc_variant rk3366_data;
extern const tsadc_variant rk3368_data;
extern const tsadc_variant rk3399_data;
extern const tsadc_variant rk3528_data;
extern const tsadc_variant rk3568_data;
extern const tsadc_variant rk3576_data;
extern const tsadc_variant rk3588_data;
extern uint32_t tsadc_read(rockchip_tsadc*tsadc,unsigned offset);
extern void tsadc_write(rockchip_tsadc*tsadc,unsigned offset,uint32_t value);
extern uint32_t tsadc_temp_to_code(const tsadc_table*table,int temperature);
extern int tsadc_get_trim_code(const tsadc_table*table,int code,int trim_base,int trim_base_frac);
extern int tsadc_code_to_temp(const tsadc_table*table,uint32_t code,int*temperature);
extern void tsadc_initialize(rockchip_tsadc*data);
extern void tsadc_set_control(rockchip_tsadc*data,bool enable);
extern void tsadc_irq_ack(rockchip_tsadc*data);
extern bool tsadc_irq_handler(unsigned irq,void*arg);
extern int tsadc_set_mode(rockchip_tsadc*data,unsigned channel,unsigned mode);

#endif
