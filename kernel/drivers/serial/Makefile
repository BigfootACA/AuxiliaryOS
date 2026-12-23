include $(TOPDIR)/kernel/drivers/serial/usb-ftdi/Makefile
include $(TOPDIR)/kernel/drivers/serial/boot-trace/Makefile
include $(TOPDIR)/kernel/drivers/serial/virtio-console/Makefile
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/serial.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/serdev.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/serdev-tty.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/configuration.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/pl01x.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/pl01x-control.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/ns16550.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/ns16550-control.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/pci-serial.c.o
obj-y :=
obj-$(CONFIG_SERIAL_BCM2835) += bcm2835_aux.c.o
obj-$(CONFIG_SERIAL_QCOM) += msm_uartdm.c.o msm-uartdm-resources.c.o msm-uartdm-irq.c.o \
	msm-uartdm-control.c.o msm_geni.c.o msm-geni-resources.c.o msm-geni-fifo-irq.c.o \
	msm-geni-serdev.c.o msm-geni-control.c.o
obj-$(CONFIG_SERIAL_QCOM) += msm-uartdm-dma.c.o
obj-$(CONFIG_SERIAL_QCOM) += msm-geni-dma.c.o
target-kernel-drivers-serial += $(addprefix $(O)/kernel/drivers/serial/,$(obj-y))
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/ramoops.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/ramoops-params.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/screen.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/screen-panic.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/usb-ftdi/builtin.a
$(O)/kernel/drivers/serial/builtin.a: $(target-kernel-drivers-serial)
target-kernel-drivers += $(O)/kernel/drivers/serial/builtin.a
