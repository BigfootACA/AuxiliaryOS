target-kernel-drivers-connections-i2c += $(O)/kernel/drivers/connections/i2c/i2c-algo-bit.c.o
target-kernel-drivers-connections-i2c += $(O)/kernel/drivers/connections/i2c/i2c-gpio.c.o
include $(TOPDIR)/kernel/drivers/connections/i2c/rk3x/Makefile
include $(TOPDIR)/kernel/drivers/connections/i2c/core/Makefile
target-kernel-drivers-connections-i2c += $(O)/kernel/drivers/connections/i2c/bcm2835-i2c.c.o
include $(TOPDIR)/kernel/drivers/connections/i2c/mv64xxx-i2c/Makefile
include $(TOPDIR)/kernel/drivers/connections/i2c/qcom-geni-i2c/Makefile
target-kernel-drivers-connections-i2c += $(O)/kernel/drivers/connections/i2c/dev.c.o
target-kernel-drivers-connections-i2c += $(O)/kernel/drivers/connections/i2c/smbus.c.o
target-kernel-drivers-connections-i2c += $(O)/kernel/drivers/connections/i2c/virtio-i2c.c.o
target-kernel-drivers-connections-i2c += $(O)/kernel/drivers/connections/i2c/mux.c.o
target-kernel-drivers-connections-i2c += $(O)/kernel/drivers/connections/i2c/pca954x.c.o
$(O)/kernel/drivers/connections/i2c/builtin.a: $(target-kernel-drivers-connections-i2c)
target-kernel-drivers-connections += $(O)/kernel/drivers/connections/i2c/builtin.a
