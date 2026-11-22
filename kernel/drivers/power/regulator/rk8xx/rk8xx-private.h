/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_REGULATOR_RK8XX_PRIVATE_H
#define KERNEL_DRIVERS_POWER_REGULATOR_RK8XX_PRIVATE_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <list.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/connections/i2c.h>
#include <kernel/connections/spi.h>
#include <kernel/core/irq.h>
#include <kernel/core/reboot.h>
#include <kernel/time/rtc.h>
#include <kernel/time/rtc.h>
#include <kernel/interaction/input/input.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/pinctrl.h>
#include <kernel/soc/clock.h>
#include <kernel/power/regulator.h>

#define RK8XX_MAX_RAILS 24

enum rk8xx_variant {
	RK801 = 1,
	RK805,
	RK806,
	RK808,
	RK809,
	RK816,
	RK817,
	RK818,
};

typedef struct rk8xx_range {
	uint32_t min_uV;
	uint16_t min_sel;
	uint16_t max_sel;
	uint32_t step_uV;
} rk8xx_range;

typedef struct rk8xx_rail_info {
	const char *name;
	const char *supply;
	uint16_t vsel_reg;
	uint16_t enable_reg;
	uint16_t apply_reg;
	uint16_t mode_reg;
	uint8_t vsel_mask;
	uint8_t enable_mask;
	uint8_t enable_value;
	uint8_t disable_value;
	uint8_t apply_bit;
	uint8_t mode_mask;
	uint16_t n_voltages;
	uint32_t min_uV;
	uint32_t step_uV;
	const rk8xx_range *ranges;
	uint8_t nranges;
} rk8xx_rail_info;

typedef struct rk8xx_data rk8xx_data;
typedef struct rk817_charger rk817_charger;

typedef struct rk8xx_pin_config {
	uint16_t reg;
	uint16_t fun_reg;
	uint8_t fun_mask;
	uint8_t dir_mask;
	uint8_t val_mask;
} rk8xx_pin_config;

typedef struct rk8xx_pin_variant {
	const char *const *pins;
	const char *const *functions;
	const rk8xx_pin_config *configs;
	unsigned npins;
	unsigned nfunctions;
	unsigned gpio_mux;
} rk8xx_pin_variant;

typedef struct rk8xx_clock {
	rk8xx_data *pmic;
	clk_hw hw;
} rk8xx_clock;

typedef struct rk8xx_rail {
	rk8xx_data *pmic;
	const rk8xx_rail_info *info;
	regulator_desc desc;
	regulator_dev *rdev;
} rk8xx_rail;

typedef struct rk8xx_rtc_regs {
	uint16_t seconds;
	uint16_t alarm_seconds;
	uint16_t control;
	uint16_t status;
	uint16_t interrupt;
	uint16_t parent_status;
	uint16_t parent_mask;
	uint8_t parent_alarm_bit;
} rk8xx_rtc_regs;

typedef struct rk8xx_pwrkey_irq {
	uint16_t status;
	uint16_t mask;
	uint8_t fall_bit;
	uint8_t rise_bit;
} rk8xx_pwrkey_irq;

typedef struct rk8xx_calendar {
	unsigned year;
	unsigned month;
	unsigned day;
	unsigned hour;
	unsigned minute;
	unsigned second;
	unsigned wday;
} rk8xx_calendar;

struct rk8xx_data {
	enum rk8xx_variant variant;
	i2c_client *i2c;
	spi_device *spi;
	device *dev;
	of_node node;
	mutex lock;
	rk8xx_clock clocks[2];
	clk_hw *clock_hws[2];
	clk_provider clock_provider;
	char clock_names[2][64];
	unsigned clock_count;
	const rk8xx_pin_variant *pin_variant;
	gpio_chip gpio;
	pinctrl_dev *pinctrl;
	pinctrl_desc pinctrl_desc;
	pinctrl_pin_desc pin_descs[3];
	unsigned pin_numbers[3];
	char gpio_label[64];
	rk8xx_rail rails[RK8XX_MAX_RAILS];
	unsigned rail_count;
	device rtc_dev;
	const rk8xx_rtc_regs *rtc_regs;
	spinlock rtc_irq_lock;
	wait_queue rtc_irq_wait;
	task *rtc_irq_worker;
	unsigned rtc_irq;
	bool rtc_irq_pending;
	bool rtc_irq_stopping;
	bool rtc_irq_claimed;
	bool rtc_irq_initialized;
	bool rtc_registered;
	input_dev pwrkey_input;
	bool pwrkey_registered;
	rk817_charger *charger;
	bool reboot_registered;
};

extern unsigned rk8xx_mask_shift(uint8_t mask);
extern int rk8xx_read_unlocked(rk8xx_data *data, uint16_t reg, uint8_t *value);
extern int rk8xx_write_unlocked(rk8xx_data *data, uint16_t reg, uint8_t value);
extern int rk8xx_read(rk8xx_data *data, uint16_t reg, uint8_t *value);
extern int rk8xx_write(rk8xx_data *data, uint16_t reg, uint8_t value);
extern int rk8xx_bulk_read(rk8xx_data *data, uint16_t reg, uint8_t *buffer,size_t count);
extern int rk8xx_bulk_write(rk8xx_data *data, uint16_t reg,const uint8_t *buffer, size_t count);
extern int rk8xx_update_bits(rk8xx_data *data, uint16_t reg, uint8_t mask,uint8_t value);

extern void rk8xx_variant_rails(enum rk8xx_variant variant,const rk8xx_rail_info **rails, unsigned *count);
extern int rk8xx_register_rails(rk8xx_data *data);
extern int rk8xx_unregister_rails(rk8xx_data *data);
extern int rk817_register_charger(rk8xx_data *data);
extern int rk817_unregister_charger(rk8xx_data *data);
extern int rk817_charger_handle_irq(rk8xx_data *data);
extern int rk817_charger_mask_irq(rk8xx_data *data,bool mask);
extern int rk8xx_pre_init(rk8xx_data *data);
#ifdef CONFIG_SELFTEST
extern const rtc_ops rk8xx_rtc_ops;
extern void rk8xx_rtc_test_set_irq_hook(void(*hook)(void*),void*priv);
extern int rk8xx_rtc_test_irq(device*dev);
#endif
extern const rk8xx_pwrkey_irq *rk8xx_get_pwrkey_irq(enum rk8xx_variant variant);
extern int rk8xx_register_system_controller(rk8xx_data *data);
extern int rk8xx_unregister_system_controller(rk8xx_data *data);
extern int rk8xx_register_rtc(rk8xx_data *data);
extern int rk8xx_unregister_rtc(rk8xx_data *data);
extern int rk8xx_raw_to_time(const rk8xx_calendar *raw, time_t *out);
extern int rk8xx_time_to_raw(time_t value, rk8xx_calendar *raw);
extern int rk8xx_decode_calendar(const uint8_t *data, bool weekday,rk8xx_calendar *calendar);
extern void rk8xx_encode_calendar(const rk8xx_calendar *calendar, uint8_t *data,bool weekday);
extern int rk8xx_rtc_alarm_enable(device *dev, bool enable);
extern int rk8xx_rtc_read_time(device *dev, timespec *time);
extern int rk8xx_rtc_set_time(device *dev, const timespec *time);
extern void rk8xx_pwrkey_report(rk8xx_data *data, bool pressed);
extern int rk8xx_register_pwrkey(rk8xx_data *data);
extern int rk8xx_unregister_pwrkey(rk8xx_data *data);
extern int rk8xx_register_parent_irq(rk8xx_data *data);
extern int rk8xx_unregister_parent_irq(rk8xx_data *data);
extern const rk8xx_pin_variant *rk8xx_get_pin_variant(enum rk8xx_variant variant);
extern int rk8xx_pin_set_mux(rk8xx_data *data, unsigned pin, unsigned mux);
extern int rk8xx_pin_set_direction(rk8xx_data *data, unsigned pin, bool input);
extern int rk8xx_gpio_set(gpio_chip *chip, unsigned offset, bool value);
extern const gpio_ops rk8xx_gpio_ops;
extern int rk8xx_register_pins(rk8xx_data *data);
extern int rk8xx_unregister_pins(rk8xx_data *data);
extern int rk8xx_apply_default_pins(rk8xx_data *data);
extern int rk8xx_register_clocks(rk8xx_data *data);
extern int rk8xx_unregister_clocks(rk8xx_data *data);
extern const regulator_ops rk8xx_ops;
extern int rk8xx_set_mode(regulator_dev *rdev, unsigned mode);
extern bool rk8xx_node_name_equal(const char *node, size_t length, const char *name);

#endif
