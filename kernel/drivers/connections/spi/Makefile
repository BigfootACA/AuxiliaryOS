target-kernel-drivers-connections-spi += $(O)/kernel/drivers/connections/spi/core.c.o
target-kernel-drivers-connections-spi += $(if $(CONFIG_SPI_BCM2835),$(O)/kernel/drivers/connections/spi/bcm2835-spi.c.o)
target-kernel-drivers-connections-spi += $(if $(CONFIG_SPI_BCM2835),$(O)/kernel/drivers/connections/spi/bcm2835-aux-spi.c.o)
include $(if $(CONFIG_SPI_SUN6I),$(TOPDIR)/kernel/drivers/connections/spi/sun6i-spi/Makefile)
include $(if $(CONFIG_SPI_ROCKCHIP),$(TOPDIR)/kernel/drivers/connections/spi/rockchip-spi/Makefile)
target-kernel-drivers-connections-spi += $(if $(CONFIG_SPI_ROCKCHIP),$(O)/kernel/drivers/connections/spi/rockchip-sfc.c.o)
include $(if $(CONFIG_SPI_QCOM_GENI),$(TOPDIR)/kernel/drivers/connections/spi/qcom-geni-spi/Makefile)
include $(if $(CONFIG_SPI_QCOM_QUP),$(TOPDIR)/kernel/drivers/connections/spi/qcom-qup/Makefile)
include $(if $(CONFIG_SPI_QCOM_QSPI),$(TOPDIR)/kernel/drivers/connections/spi/qcom-qspi/Makefile)
target-kernel-drivers-connections-spi += $(O)/kernel/drivers/connections/spi/message.c.o
target-kernel-drivers-connections-spi += $(if $(CONFIG_SPI_VIRTIO),$(O)/kernel/drivers/connections/spi/virtio-spi.c.o)
$(O)/kernel/drivers/connections/spi/builtin.a: $(target-kernel-drivers-connections-spi)
target-kernel-drivers-connections += $(O)/kernel/drivers/connections/spi/builtin.a
