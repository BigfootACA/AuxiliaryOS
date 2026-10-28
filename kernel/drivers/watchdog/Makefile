target-kernel-drivers-watchdog += $(O)/kernel/drivers/watchdog/core.c.o
obj-y :=
obj-$(CONFIG_WATCHDOG_SUNXI) += sunxi-watchdog.c.o
obj-$(CONFIG_WATCHDOG_BCM2835) += bcm2835-watchdog.c.o
obj-$(CONFIG_WATCHDOG_DW) += dw-wdt.c.o
obj-$(CONFIG_WATCHDOG_QCOM) += qcom-wdt.c.o gunyah-wdt.c.o
obj-$(CONFIG_WATCHDOG_SBSA) += sbsa-gwdt.c.o
obj-$(CONFIG_WATCHDOG_I6300ESB) += i6300esb.c.o
target-kernel-drivers-watchdog += $(addprefix $(O)/kernel/drivers/watchdog/,$(obj-y))
$(O)/kernel/drivers/watchdog/builtin.a: $(target-kernel-drivers-watchdog)
target-kernel-drivers += $(O)/kernel/drivers/watchdog/builtin.a
