ifneq ($(filter arm arm64,$(ARCH)),)
include $(TOPDIR)/kernel/drivers/soc/intc/gic-v3/Makefile
include $(TOPDIR)/kernel/drivers/soc/intc/gic-v3-its/Makefile

target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-common.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v2.c.o
target-kernel-drivers-soc-intc += $(target-kernel-drivers-soc-intc-gic-v3)
target-kernel-drivers-soc-intc += $(target-kernel-drivers-soc-intc-gic-v3-its)
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v3-mbi.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v2m.c.o
obj-y :=
obj-$(CONFIG_ARM_GIC_V5) += gic-v5.c.o gic-v5-irs.c.o gic-v5-its.c.o gic-v5-iwb.c.o
obj-$(CONFIG_IRQ_BCM2835) += brcmstb-l2.c.o bcm2836-local-intc.c.o bcm2836-armctrl-intc.c.o
obj-$(CONFIG_IRQ_QCOM_PDC) += qcom-pdc-intc.c.o
obj-$(CONFIG_IRQ_SUNXI) += sun4i-intc.c.o sunxi-nmi.c.o sun6i-r.c.o
target-kernel-drivers-soc-intc += $(addprefix $(O)/kernel/drivers/soc/intc/,$(obj-y))
endif
$(O)/kernel/drivers/soc/intc/builtin.a: $(target-kernel-drivers-soc-intc)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/intc/builtin.a
