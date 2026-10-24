/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_INTERACTION_LEDS_QCOM_SPMI_FLASH_H
#define KERNEL_DRIVERS_INTERACTION_LEDS_QCOM_SPMI_FLASH_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/interaction/led.h>

#define QCOM_FLASH_TYPE_REG 0x04U
#define QCOM_FLASH_TYPE_VALUE 0x18U
#define QCOM_FLASH_SUBTYPE_REG 0x05U
#define QCOM_FLASH_SUBTYPE_PMI8998 0x03U
#define QCOM_FLASH_SUBTYPE_PM8150 0x04U
#define QCOM_FLASH_SUBTYPE_4CH 0x07U
#define QCOM_FLASH_MODULE_ENABLE 0x46U
#define QCOM_FLASH_MODULE_ENABLE_BIT BIT(7)
#define QCOM_FLASH_TIMER_ENABLE BIT(7)
#define QCOM_FLASH_STROBE_ACTIVE_HIGH BIT(0)
#define QCOM_FLASH_MAX_TORCH_UA 500000U
#define QCOM_FLASH_MAX_FLASH_UA 1500000U
#define QCOM_FLASH_TOTAL_MAX_UA 2000000U
#define QCOM_FLASH_TORCH_STEP_UA 5000U
#define QCOM_FLASH_FLASH_STEP_UA 12500U
#define QCOM_FLASH_TIMEOUT_MAX_US 1280000U
#define QCOM_FLASH_TIMEOUT_STEP_US 10000U
#define QCOM_FLASH_LED_FULL 255U
#define QCOM_FLASH_MAX_LEDS 4U
#define QCOM_FLASH_MAX_SOURCES 2U
#define QCOM_LED_COLOR_COUNT 15U

typedef enum qcom_flash_kind{
	QCOM_FLASH_3CH_PMI8998,
	QCOM_FLASH_3CH,
	QCOM_FLASH_4CH,
}qcom_flash_kind;

typedef struct qcom_flash_registers{
	uint16_t status1;
	uint16_t status2;
	uint16_t status3;
	uint16_t timer;
	uint16_t itarget;
	uint16_t iresolution;
	uint16_t strobe;
	uint16_t channel_enable;
	uint16_t torch_clamp;
	uint8_t channels;
}qcom_flash_registers;

typedef struct qcom_flash_controller qcom_flash_controller;

typedef struct qcom_flash_led{
	qcom_flash_controller*controller;
	of_node node;
	led_device led;
	char*name;
	uint8_t sources[QCOM_FLASH_MAX_SOURCES];
	uint8_t source_count;
	uint32_t torch_max_ua;
	uint32_t flash_max_ua;
	uint32_t flash_timeout_us;
	uint32_t current_ua;
	unsigned initial_brightness;
	led_trigger default_trigger;
	bool registered;
}qcom_flash_led;

struct qcom_flash_controller{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	qcom_flash_kind kind;
	qcom_flash_registers registers;
	qcom_flash_led leds[QCOM_FLASH_MAX_LEDS];
	mutex lock;
	uint32_t total_current_ua;
	uint8_t enabled_channels;
	uint8_t used_channels;
	uint8_t torch_clamp;
	unsigned count;
};

extern int qcom_flash_read(qcom_flash_controller*flash,uint16_t offset,uint8_t*value);
extern int qcom_flash_write(qcom_flash_controller*flash,uint16_t offset,uint8_t value);
extern int qcom_flash_commit_channels(qcom_flash_controller*flash);
extern int qcom_flash_add_led(qcom_flash_controller*flash,int child);
/* Downstream describes each channel as a flash node plus torch and switch nodes; the flash node is the LED. */
extern bool qcom_flash_downstream_led(const qcom_flash_controller*flash,int child);

#endif
