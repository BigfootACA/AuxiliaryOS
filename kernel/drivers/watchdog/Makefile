target-kernel-drivers-watchdog += $(O)/kernel/drivers/watchdog/core.c.o
target-kernel-drivers-watchdog += $(O)/kernel/drivers/watchdog/sunxi-watchdog.c.o
target-kernel-drivers-watchdog += $(O)/kernel/drivers/watchdog/bcm2835-watchdog.c.o
target-kernel-drivers-watchdog += $(O)/kernel/drivers/watchdog/dw-wdt.c.o
target-kernel-drivers-watchdog += $(O)/kernel/drivers/watchdog/qcom-wdt.c.o
target-kernel-drivers-watchdog += $(O)/kernel/drivers/watchdog/gunyah-wdt.c.o
target-kernel-drivers-watchdog += $(O)/kernel/drivers/watchdog/i6300esb.c.o
$(O)/kernel/drivers/watchdog/builtin.a: $(target-kernel-drivers-watchdog)
target-kernel-drivers += $(O)/kernel/drivers/watchdog/builtin.a
