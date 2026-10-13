/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_LPASS_LPI_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_LPASS_LPI_H

#define TAG "qcom-lpass-lpi"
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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include"../qcom-lpass-lpi-data.h"

#define LPI_MAX_PINS             32U
#define LPI_TLMM_REG_OFFSET      0x1000U
#define LPI_SLEW_RATE_CTL_REG    0xa000U
#define LPI_GPIO_CFG_REG         0x00U
#define LPI_GPIO_VALUE_REG       0x04U
#define LPI_GPIO_PULL_MASK       0x00000003U
#define LPI_GPIO_FUNCTION_MASK   0x0000003cU
#define LPI_GPIO_FUNCTION_SHIFT  2U
#define LPI_GPIO_STRENGTH_MASK   0x000001c0U
#define LPI_GPIO_STRENGTH_SHIFT  6U
#define LPI_GPIO_OE              BIT(9)
#define LPI_GPIO_VALUE_IN        BIT(0)
#define LPI_GPIO_VALUE_OUT       BIT(1)
#define LPI_SLEW_RATE_MAX        3U

enum lpi_mux{
	LPI_MUX_GPIO,
	LPI_MUX_DMIC1_CLK,
	LPI_MUX_DMIC1_DATA,
	LPI_MUX_DMIC2_CLK,
	LPI_MUX_DMIC2_DATA,
	LPI_MUX_DMIC3_CLK,
	LPI_MUX_DMIC3_DATA,
	LPI_MUX_DMIC4_CLK,
	LPI_MUX_DMIC4_DATA,
	LPI_MUX_I2S1_CLK,
	LPI_MUX_I2S1_DATA,
	LPI_MUX_I2S1_WS,
	LPI_MUX_I2S2_CLK,
	LPI_MUX_I2S2_DATA,
	LPI_MUX_I2S2_WS,
	LPI_MUX_I2S3_CLK,
	LPI_MUX_I2S3_DATA,
	LPI_MUX_I2S3_WS,
	LPI_MUX_QUA_MI2S_DATA,
	LPI_MUX_QUA_MI2S_SCLK,
	LPI_MUX_QUA_MI2S_WS,
	LPI_MUX_SWR_RX_CLK,
	LPI_MUX_SWR_RX_DATA,
	LPI_MUX_SWR_TX_CLK,
	LPI_MUX_SWR_TX_DATA,
	LPI_MUX_WSA_SWR_CLK,
	LPI_MUX_WSA_SWR_DATA,
	LPI_MUX_WSA2_SWR_CLK,
	LPI_MUX_WSA2_SWR_DATA,
	LPI_MUX_EXT_MCLK1_A,
	LPI_MUX_EXT_MCLK1_B,
	LPI_MUX_EXT_MCLK1_C,
	LPI_MUX_NONE=-1,
};

typedef struct lpi_pinctrl{
	device*dev;
	const lpi_variant*variant;
	uint8_t*base;
	size_t size;
	uint8_t*slew_base;
	size_t slew_size;
	spinlock lock;
	pinctrl_dev*pctldev;
	pinctrl_desc desc;
	gpio_chip gpio;
	clk*clocks[2];
	bool clock_enabled[2];
	bool ever_gpio[LPI_MAX_PINS];
}lpi_pinctrl;

extern const lpi_variant sc7280_variant;
extern const lpi_variant sc8280xp_variant;
extern const lpi_group*lpi_group_for_pin(const lpi_variant*variant,unsigned pin,unsigned*selector);
extern bool lpi_reg_fits(const lpi_pinctrl*p,unsigned pin,unsigned offset);
extern uint32_t lpi_read(lpi_pinctrl*p,unsigned pin,unsigned offset);
extern void lpi_write(lpi_pinctrl*p,unsigned pin,unsigned offset,uint32_t value);
extern int lpi_mux_position(const lpi_group*group,unsigned function,unsigned*position);
extern int lpi_set_mux_position(lpi_pinctrl*p,unsigned group,unsigned position);
extern int lpi_set_pin_mux_position(lpi_pinctrl*p,unsigned pin,unsigned position);
extern int lpi_config_slew(lpi_pinctrl*p,unsigned pin,uint32_t rate);
extern const pinctrl_ops lpi_pinctrl_ops;
extern const gpio_ops lpi_gpio_ops;
extern int lpi_validate(lpi_pinctrl*p);
extern void lpi_release(lpi_pinctrl*p);
extern int lpi_get_clocks(lpi_pinctrl*p);

#endif
