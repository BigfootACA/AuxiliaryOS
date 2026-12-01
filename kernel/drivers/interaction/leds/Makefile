target-kernel-drivers-interaction-leds += $(O)/kernel/drivers/interaction/leds/core.c.o
target-kernel-drivers-interaction-leds += $(O)/kernel/drivers/interaction/leds/ipcbus.c.o
ifeq ($(CONFIG_LEDS_HARDWARE),y)
include $(TOPDIR)/kernel/drivers/interaction/leds/qcom-spmi-flash/Makefile
target-kernel-drivers-interaction-leds += $(O)/kernel/drivers/interaction/leds/gpio-leds.c.o
target-kernel-drivers-interaction-leds += $(O)/kernel/drivers/interaction/leds/pca9552.c.o
target-kernel-drivers-interaction-leds += $(O)/kernel/drivers/interaction/leds/qcom-qpnp-rgb.c.o
target-kernel-drivers-interaction-leds += $(O)/kernel/drivers/interaction/leds/lm3644.c.o
target-kernel-drivers-interaction-leds += $(O)/kernel/drivers/interaction/leds/qcom-spmi-flash/builtin.a
endif
$(O)/kernel/drivers/interaction/leds/builtin.a: $(target-kernel-drivers-interaction-leds)
target-kernel-drivers-interaction += $(O)/kernel/drivers/interaction/leds/builtin.a
