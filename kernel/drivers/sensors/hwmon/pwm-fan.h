/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SENSORS_HWMON_PWM_FAN_H
#define KERNEL_DRIVERS_SENSORS_HWMON_PWM_FAN_H
#include<kernel/core/driver.h>
#include<kernel/sensors/thermal.h>

/* The cooling device of a started pwm-fan device, or NULL; for its tests. */
extern thermal_cooling_device*pwm_fan_cooling(device*dev);
/* For its tests: run the reboot notifier now; hold or drop the fan's lock from outside. */
extern void pwm_fan_test_reboot(device*dev);
extern int pwm_fan_test_hold_lock(device*dev,bool hold);

#endif
