include $(TOPDIR)/kernel/drivers/rtc/hym8563/Makefile
include $(TOPDIR)/kernel/drivers/rtc/sun6i-rtc/Makefile
include $(TOPDIR)/kernel/drivers/rtc/rtc-ds1307/Makefile
include $(TOPDIR)/kernel/drivers/rtc/m41t80/Makefile
include $(TOPDIR)/kernel/drivers/rtc/rs5c372/Makefile

obj-y := rtc.c.o ipcbus.c.o
obj-$(CONFIG_RTC_DRV_PL031) += pl031.c.o
obj-$(CONFIG_RTC_DRV_SUN6I) += $(patsubst $(O)/kernel/drivers/rtc/%,%,$(target-kernel-drivers-rtc-sun6i-rtc))
obj-$(CONFIG_RTC_DRV_HYM8563) += $(patsubst $(O)/kernel/drivers/rtc/%,%,$(target-kernel-drivers-rtc-hym8563))
obj-$(CONFIG_RTC_DRV_M41T80) += $(patsubst $(O)/kernel/drivers/rtc/%,%,$(target-kernel-drivers-rtc-m41t80))
obj-$(CONFIG_RTC_DRV_RS5C372) += $(patsubst $(O)/kernel/drivers/rtc/%,%,$(target-kernel-drivers-rtc-rs5c372))
obj-$(CONFIG_RTC_DRV_PM8XXX) += pm8xxx.c.o
obj-$(CONFIG_RTC_DRV_DS1307) += $(patsubst $(O)/kernel/drivers/rtc/%,%,$(target-kernel-drivers-rtc-rtc-ds1307))
target-kernel-drivers-rtc += $(addprefix $(O)/kernel/drivers/rtc/,$(obj-y))
$(O)/kernel/drivers/rtc/builtin.a: $(target-kernel-drivers-rtc)
target-kernel-drivers += $(O)/kernel/drivers/rtc/builtin.a
