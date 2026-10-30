target-kernel-drivers-connections-gpio += $(if $(CONFIG_GPIO_TC956X),$(O)/kernel/drivers/connections/gpio/gpio-tc956x.c.o)
target-kernel-drivers-connections-gpio += $(O)/kernel/drivers/connections/gpio/gpio-regmap.c.o
target-kernel-drivers-connections-gpio += $(O)/kernel/drivers/connections/gpio/lease.c.o
include $(TOPDIR)/kernel/drivers/connections/gpio/core/Makefile
target-kernel-drivers-connections-gpio += $(O)/kernel/drivers/connections/gpio/cdev.c.o
include $(TOPDIR)/kernel/drivers/connections/gpio/cdev-line/Makefile
include $(TOPDIR)/kernel/drivers/connections/gpio/ipcbus/Makefile
target-kernel-drivers-connections-gpio += $(if $(CONFIG_GPIO_PL061),$(O)/kernel/drivers/connections/gpio/pl061.c.o)
target-kernel-drivers-connections-gpio += $(if $(CONFIG_GPIO_PCA953X),$(O)/kernel/drivers/connections/gpio/pca953x.c.o)
include $(if $(CONFIG_GPIO_ROCKCHIP),$(TOPDIR)/kernel/drivers/connections/gpio/rockchip-gpio/Makefile)
target-kernel-drivers-connections-gpio += $(if $(CONFIG_GPIO_VIRTIO),$(O)/kernel/drivers/connections/gpio/virtio-gpio.c.o)
$(O)/kernel/drivers/connections/gpio/builtin.a: $(target-kernel-drivers-connections-gpio)
target-kernel-drivers-connections += $(O)/kernel/drivers/connections/gpio/builtin.a
