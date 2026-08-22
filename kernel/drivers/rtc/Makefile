include $(TOPDIR)/kernel/drivers/rtc/m41t80/Makefile
include $(TOPDIR)/kernel/drivers/rtc/rs5c372/Makefile

target-kernel-drivers-rtc += $(O)/kernel/drivers/rtc/rtc.c.o
target-kernel-drivers-rtc += $(O)/kernel/drivers/rtc/pl031.c.o
target-kernel-drivers-rtc += $(target-kernel-drivers-rtc-m41t80)
target-kernel-drivers-rtc += $(target-kernel-drivers-rtc-rs5c372)
target-kernel-drivers-rtc += $(O)/kernel/drivers/rtc/sun6i.c.o
$(O)/kernel/drivers/rtc/builtin.a: $(target-kernel-drivers-rtc)
target-kernel-drivers += $(O)/kernel/drivers/rtc/builtin.a
