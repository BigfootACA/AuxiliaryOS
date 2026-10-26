target-kernel-drivers-sensors-hwmon += $(O)/kernel/drivers/sensors/hwmon/core.c.o
target-kernel-drivers-sensors-hwmon += $(O)/kernel/drivers/sensors/hwmon/iio-hwmon.c.o
target-kernel-drivers-sensors-hwmon += $(if $(CONFIG_HWMON_PWM_FAN),$(O)/kernel/drivers/sensors/hwmon/pwm-fan.c.o)
ifeq ($(CONFIG_HWMON_I2C),y)
target-kernel-drivers-sensors-hwmon += $(O)/kernel/drivers/sensors/hwmon/tmp105.c.o
target-kernel-drivers-sensors-hwmon += $(O)/kernel/drivers/sensors/hwmon/tmp421.c.o
target-kernel-drivers-sensors-hwmon += $(O)/kernel/drivers/sensors/hwmon/emc1403.c.o
target-kernel-drivers-sensors-hwmon += $(O)/kernel/drivers/sensors/hwmon/dps310.c.o
include $(TOPDIR)/kernel/drivers/sensors/hwmon/pmbus/Makefile
endif
$(O)/kernel/drivers/sensors/hwmon/builtin.a: $(target-kernel-drivers-sensors-hwmon)
target-kernel-drivers-sensors += $(O)/kernel/drivers/sensors/hwmon/builtin.a
