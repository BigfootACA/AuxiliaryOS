// SPDX-License-Identifier: LGPL-3.0-or-later
// a trip interrupt has to make the thermal core look again, without waiting for a poll

#define TAG "thermal-irq-test"
#include <errno.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/sensors/thermal.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/thermal/qcom-spmi-adc-tm/qcom-spmi-adc-tm.h"
#include "../../drivers/thermal/qcom-spmi-temp-alarm/qcom-spmi-temp-alarm.h"
#ifdef CONFIG_THERMAL_ROCKCHIP
#include "../../drivers/thermal/rockchip-thermal/rockchip-tsadc.h"
#endif

static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good) {
		passed++;
		return;
	}
	failed++;
	log_error("FAIL: %s", message);
}

static unsigned int requests(void)
{
	return __atomic_load_n(&thermal_update_requests, __ATOMIC_ACQUIRE);
}

static void test_adc_tm(void)
{
	static qcom_spmi_adc_tm tm;
	unsigned int before;

	memset(&tm, 0, sizeof(tm));
	tm.variant = &qcom_adc_tm5_variant;
	tm.thermal.registered = true;
	before = requests();
	check(qcom_adc_tm_irq(0, &tm) && requests() != before, "an ADC-TM trip interrupt asks for an update");
}

static void test_temp_alarm(void)
{
	static qpnp_tm_chip chip;
	static int adc;
	unsigned int before;

	memset(&chip, 0, sizeof(chip));
	/* with an ADC the handler reads nothing from the PMIC */
	chip.adc = (struct sensor_channel *)&adc;
	chip.thermal.registered = true;
	before = requests();
	check(qpnp_tm_irq(0, &chip) && requests() != before, "a temperature alarm interrupt asks for an update");
}

#ifdef CONFIG_THERMAL_ROCKCHIP
static void test_tsadc(void)
{
	static uint8_t registers[0x1000] __attribute__((aligned(8)));
	static rockchip_tsadc data;
	unsigned int before;

	memset(&data, 0, sizeof(data));
	data.base = registers;
	data.variant = &px30_data;
	data.thermal.registered = true;
	before = requests();
	check(tsadc_irq_handler(0, &data) && requests() != before, "a TSADC interrupt asks for an update");
}
#endif

static int thermal_irq_test(void)
{
	passed = failed = 0;
	test_adc_tm();
	test_temp_alarm();
#ifdef CONFIG_THERMAL_ROCKCHIP
	test_tsadc();
#endif
	log_info("thermal interrupts: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(thermal_irq, "thermal-irq", "thermal trip interrupts", thermal_irq_test, SELFTEST_DEFAULT);
