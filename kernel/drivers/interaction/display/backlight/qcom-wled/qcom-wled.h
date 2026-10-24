/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _QCOM_WLED_H
#define _QCOM_WLED_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/irq-thread.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/soc/spmi.h>

#define WLED_MAX_STRINGS                         4U
#define WLED_MOD_A                               0U
#define WLED_MOD_B                               1U
#define WLED_DEFAULT_BRIGHTNESS                  2048U
#define WLED3_BRIGHTNESS_MAX                     0x0fffU
#define WLED5_BRIGHTNESS_MAX_12BIT               0x0fffU
#define WLED5_BRIGHTNESS_MAX_15BIT               0x7fffU

#define WLED_CTRL_FAULT_STATUS                   0x08U
#define WLED_FAULT_ILIM                          BIT(0)
#define WLED_FAULT_OVP                           BIT(1)
#define WLED5_FAULT_OVP_PREALARM                 BIT(4)
#define WLED_CTRL_INT_RT_STS                     0x10U
#define WLED_INT_OVP                             BIT(1)
#define WLED_CTRL_MODULE_ENABLE                  0x46U
#define WLED_MODULE_ENABLE                       BIT(7)
#define WLED_CTRL_FEEDBACK                       0x48U
#define WLED_CTRL_SWITCH_FREQ                    0x4cU
#define WLED_SWITCH_FREQ_MASK                    0x0fU
#define WLED_CTRL_OVP                            0x4dU
#define WLED34_OVP_MASK                          0x03U
#define WLED5_OVP_MASK                           0x0fU
#define WLED_CTRL_BOOST_ILIMIT                   0x4eU
#define WLED_BOOST_ILIMIT_MASK                   0x07U
#define WLED4_CTRL_SHORT_PROTECT                 0x5eU
#define WLED4_SHORT_ENABLE                       BIT(7)
#define WLED5_CTRL_OVP_INT_CTL                   0x5fU
#define WLED5_OVP_TIMER_MASK                     0x07U
#define WLED4_CTRL_SEC_ACCESS                    0xd0U
#define WLED4_SEC_UNLOCK                         0xa5U
#define WLED4_CTRL_TEST1                         0xe2U
#define WLED4_EXTERNAL_PFET                      0x09U

#define WLED3_SINK_BRIGHTNESS(n)                 (0x40U+(n))
#define WLED3_SINK_SYNC                          0x47U
#define WLED3_SINK_CURRENT                       0x4fU
#define WLED3_SINK_CURRENT_MASK                  0xe0U
#define WLED3_SINK_CURRENT_SHIFT                 5U
#define WLED3_STRING_MOD_ENABLE(n)               (0x60U+(n)*0x10U)
#define WLED3_STRING_MOD_MASK                    BIT(7)
#define WLED3_STRING_FULL_SCALE(n)               (0x62U+(n)*0x10U)
#define WLED3_STRING_FULL_SCALE_MASK             0x1fU
#define WLED3_STRING_MOD_SOURCE(n)               (0x63U+(n)*0x10U)
#define WLED3_STRING_MOD_SOURCE_MASK             BIT(0)
#define WLED3_STRING_MOD_SOURCE_EXTERNAL         BIT(0)
#define WLED3_STRING_CABC(n)                     (0x66U+(n)*0x10U)
#define WLED3_STRING_CABC_MASK                   BIT(7)

#define WLED4_SINK_CURRENT                       0x46U
#define WLED4_SINK_CURRENT_MASK                  0xf0U
#define WLED4_SINK_CURRENT_SHIFT                 4U
/* QPNP_WLED_* fields from downstream leds-qpnp-wled.c. */
#define WLED4_SINK_MOD                            0x4aU
#define WLED4_MOD_FREQ_SHIFT                      6U
#define WLED4_ACC_CLK_FREQ_SHIFT                  3U
#define WLED4_DIM_HYB                             BIT(2)
#define WLED4_DIM_DIG                             BIT(0)
#define WLED4_SINK_HYB_THRES                      0x4bU
#define WLED4_HYB_THRES_MASK                      0x07U
#define WLED4_HYB_THRES_MIN                       78U
#define WLED4_SINK_TEST5                          0xe6U
/* QPNP_WLED_SINK_TEST5_DIG/HYB, downstream TEST5 configuration. */
#define WLED4_SINK_TEST5_DIG                      0x1eU
#define WLED4_SINK_TEST5_HYB                      0x14U
#define WLED4_STRING_SYNC_DLY(n)                 (0x51U+(n)*0x10U)
#define WLED4_SYNC_DLY_MASK                       0x07U
#define WLED4_SYNC_DLY_STEP_US                    200U
#define WLED4_STRING_MOD_ENABLE(n)               (0x50U+(n)*0x10U)
#define WLED4_STRING_MOD_MASK                    BIT(7)
#define WLED4_STRING_FULL_SCALE(n)               (0x52U+(n)*0x10U)
#define WLED4_STRING_FULL_SCALE_MASK             0x0fU
#define WLED4_STRING_CABC(n)                     (0x56U+(n)*0x10U)
#define WLED4_STRING_CABC_MASK                   BIT(7)
#define WLED4_SINK_BRIGHTNESS(n)                 (0x57U+(n)*0x10U)

#define WLED5_MOD_A_ENABLE                       0x50U
#define WLED5_MOD_B_ENABLE                       0x60U
#define WLED5_MOD_ENABLE_MASK                    BIT(7)
#define WLED5_MOD_A_SOURCE                       0x51U
#define WLED5_MOD_B_SOURCE                       0x61U
#define WLED5_MOD_SOURCE_MASK                    0x03U
#define WLED5_MOD_A_WIDTH                        0x52U
#define WLED5_MOD_B_WIDTH                        0x62U
#define WLED5_WIDTH_12BIT                        0U
#define WLED5_WIDTH_15BIT                        1U
#define WLED5_MOD_A_BRIGHTNESS                   0x53U
#define WLED5_MOD_B_BRIGHTNESS                   0x63U
#define WLED5_MOD_SYNC                           0x65U
#define WLED5_SYNC_A                             BIT(0)
#define WLED5_SYNC_B                             BIT(1)
#define WLED5_SYNC_MASK                          0x03U
#define WLED5_STRING_SOURCE(n)                   (0x73U+(n)*0x10U)
#define WLED5_STRING_SOURCE_MASK                 0x03U

#define WLED_SHORT_DELAY_MS                      20U
#define WLED_SHORT_COUNT_MAX                     5U
#define WLED_FAULT_WINDOW_MS                     1000U
#define WLED_AUTO_DETECT_BRIGHTNESS              200U
#define WLED_AUTO_DETECT_OVP_COUNT               5U

typedef struct wled_config{
	uint32_t boost_i_limit;
	uint32_t ovp;
	uint32_t switch_freq;
	uint32_t num_strings;
	uint32_t string_i_limit;
	uint32_t enabled_strings[WLED_MAX_STRINGS];
	uint32_t mod_sel;
	uint32_t cabc_sel;
	uint32_t sync_delay;
	uint32_t sync_write_delay;
	uint32_t mod_freq;
	uint32_t hybrid_threshold;
	uint8_t dim_mode;
	bool downstream;
	bool cs_out_en;
	bool ext_gen;
	bool cabc;
	bool external_pfet;
	bool auto_detection_enabled;
}wled_config;

typedef struct qcom_wled{
	device*dev;
	spmi_device spmi;
	backlight_device backlight;
	char*name;
	wled_config config;
	mutex lock;
	uint16_t ctrl_base;
	uint16_t sink_base;
	unsigned version;
	unsigned max_string_count;
	unsigned max_brightness;
	unsigned brightness;
	unsigned short_irq;
	unsigned ovp_irq;
	unsigned short_count;
	unsigned ovp_count;
	uint64_t last_short_ms;
	uint64_t ovp_window_ms;
	bool short_irq_registered;
	bool ovp_irq_registered;
	irq_thread*short_thread;
	irq_thread*ovp_thread;
	bool module_enabled;
	bool disabled_by_short;
	bool cabc_disabled;
}qcom_wled;

extern bool wled_property_present(qcom_wled*wled,const char*name);
extern int wled_read(qcom_wled*wled,uint16_t base,uint16_t offset,uint8_t*value);
extern int wled_write(qcom_wled*wled,uint16_t base,uint16_t offset,uint8_t value);
extern int wled_update(qcom_wled*wled,uint16_t base,uint16_t offset,uint8_t mask,uint8_t value);
extern int wled4_set_brightness(qcom_wled*wled,unsigned brightness);
extern int wled_set_raw_brightness(qcom_wled*wled,unsigned brightness);
extern int wled_sync(qcom_wled*wled);
extern int wled_module_set(qcom_wled*wled,bool enable);
extern int wled_cabc_set(qcom_wled*wled,bool enable);
extern int wled_fault_status(qcom_wled*wled,bool*ovp);
extern int wled_auto_detect_locked(qcom_wled*wled);
extern int wled_parse_config(qcom_wled*wled);
extern int wled_setup(qcom_wled*wled);
extern const backlight_ops wled_backlight_ops;

#endif
