/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PWM_QCOM_LPG_H
#define KERNEL_DRIVERS_CONNECTIONS_PWM_QCOM_LPG_H

#define TAG "qcom-lpg"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/connections/pwm.h>
#include<kernel/interaction/led.h>

#define LPG_SUBTYPE_REG 0x05U
#define LPG_SUBTYPE_LPG 0x02U
#define LPG_SUBTYPE_PWM 0x0bU
#define LPG_SUBTYPE_HI_RES_PWM 0x0cU
#define LPG_SUBTYPE_LPG_LITE 0x11U
#define LPG_SIZE_CLK_REG 0x41U
#define LPG_PREDIV_CLK_REG 0x42U
#define LPG_TYPE_CONFIG_REG 0x43U
#define LPG_PWM_VALUE_REG 0x44U
#define LPG_ENABLE_CONTROL_REG 0x46U
#define LPG_SYNC_REG 0x47U
#define LPG_SEC_ACCESS_REG 0xd0U
#define LPG_DTEST_REG(line) (0xe1U+(line))

#define LPG_CLK_SELECT_MASK 0x03U
#define LPG_SIZE_SELECT BIT(2)
#define LPG_HI_RES_CLK_SELECT_MASK 0x07U
#define LPG_HI_RES_SIZE_MASK 0x70U
#define LPG_HI_RES_SIZE_SHIFT 4U
#define LPG_FREQ_PRE_DIV_MASK 0x60U
#define LPG_FREQ_PRE_DIV_SHIFT 5U
#define LPG_FREQ_EXP_MASK 0x07U
#define LPG_ENABLE_GLITCH_REMOVAL BIT(5)
#define LPG_ENABLE_OUTPUT BIT(7)
#define LPG_BUFFER_TRISTATE BIT(5)
#define LPG_SOURCE_PWM BIT(2)
#define LPG_SYNC_PWM BIT(0)

#define TRILED_SRC_SEL 0x45U
#define TRILED_ENABLE_CTL 0x46U
#define TRILED_ATC_CTL 0x47U

#define LPG_MAX_CHANNELS 8U
#define LPG_MAX_LEDS LPG_MAX_CHANNELS
#define LPG_MAX_M 7U
#define LPG_MAX_PREDIV 6U
#define LPG_NSEC_PER_SEC 1000000000ULL
#define LPG_LED_PERIOD_NS 1000000ULL
#define LPG_LED_MAX_BRIGHTNESS 511U

typedef struct lpg_channel_data{
	uint16_t base;
	uint8_t triled_mask;
	uint8_t sdam_offset;
}lpg_channel_data;

typedef struct lpg_desc{
	uint16_t lut_base;
	uint16_t lut_size;
	uint16_t triled_base;
	bool triled_has_atc;
	bool triled_has_source;
	unsigned num_channels;
	const lpg_channel_data*channels;
}lpg_desc;

typedef struct qcom_lpg qcom_lpg;

typedef struct lpg_channel{
	qcom_lpg*lpg;
	uint16_t base;
	uint16_t pwm_value;
	uint8_t triled_mask;
	uint8_t sdam_offset;
	uint8_t subtype;
	uint8_t clock_select;
	uint8_t prediv_select;
	uint8_t prediv_exp;
	uint8_t resolution_select;
	uint32_t dtest_line;
	uint32_t dtest_value;
	uint64_t period_ns;
	bool enabled;
	bool in_use;
	unsigned lut_lo,lut_count;
	struct lpg_channel*lut_next;
}lpg_channel;

typedef struct lpg_led{
	led_device led;
	lpg_channel*channel;
	char name[64];
	unsigned brightness;
	bool registered;
}lpg_led;

struct qcom_lpg{
	device*dev;
	spmi_device spmi;
	const lpg_desc*desc;
	lpg_desc single_desc;
	lpg_channel_data single_channel;
	mutex lock;
	pwm_chip chip;
	pwm_device pwms[LPG_MAX_CHANNELS];
	lpg_channel channels[LPG_MAX_CHANNELS];
	lpg_led leds[LPG_MAX_LEDS];
	char chip_name[32];
	unsigned num_leds;
	uint8_t triled_enabled;
	bool chip_registered;
	unsigned lut_first,ramp_index;
};

extern int lpg_read(qcom_lpg*lpg,uint16_t address,void*data,size_t length);
extern int lpg_write_byte(qcom_lpg*lpg,uint16_t address,uint8_t value);
extern bool lpg_is_pwm_child(fdt tree,int node);
extern int lpg_calculate_period(lpg_channel*channel,uint64_t requested);
extern void lpg_calculate_duty(lpg_channel*channel,uint64_t duty_ns);
extern int lpg_apply_channel(lpg_channel*channel);
extern const pwm_ops lpg_pwm_ops;
extern int lpg_pattern_clear(lpg_channel*channel);
extern int lpg_pwm_pattern(pwm_chip*chip,pwm_device*pwm,const pwm_state*state,
	const pwm_pattern_entry*pattern,unsigned count,unsigned flags);

#endif
