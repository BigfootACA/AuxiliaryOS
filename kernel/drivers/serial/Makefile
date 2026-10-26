include $(TOPDIR)/kernel/drivers/serial/usb-ftdi/Makefile
include $(TOPDIR)/kernel/drivers/serial/boot-trace/Makefile
include $(TOPDIR)/kernel/drivers/serial/virtio-console/Makefile
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/serial.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/serdev.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/configuration.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/pl01x.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/pl01x-control.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/ns16550.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/ns16550-control.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/pci-serial.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/bcm2835_aux.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/msm_uartdm.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/msm_geni.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/msm-geni-resources.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/msm-geni-fifo-irq.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/msm-geni-serdev.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/msm-geni-control.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/ramoops.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/screen.c.o
target-kernel-drivers-serial += $(O)/kernel/drivers/serial/usb-ftdi/builtin.a
$(O)/kernel/drivers/serial/builtin.a: $(target-kernel-drivers-serial)
target-kernel-drivers += $(O)/kernel/drivers/serial/builtin.a
