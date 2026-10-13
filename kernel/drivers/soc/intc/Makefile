include $(TOPDIR)/kernel/drivers/soc/intc/gic-v3/Makefile
include $(TOPDIR)/kernel/drivers/soc/intc/gic-v3-its/Makefile

target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-common.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v2.c.o
target-kernel-drivers-soc-intc += $(target-kernel-drivers-soc-intc-gic-v3)
target-kernel-drivers-soc-intc += $(target-kernel-drivers-soc-intc-gic-v3-its)
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v3-mbi.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v2m.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v5.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v5-irs.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v5-its.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/gic-v5-iwb.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/brcmstb-l2.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/bcm2836-local-intc.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/bcm2836-armctrl-intc.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/qcom-pdc-intc.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/sun4i-intc.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/sunxi-nmi.c.o
target-kernel-drivers-soc-intc += $(O)/kernel/drivers/soc/intc/sun6i-r.c.o
$(O)/kernel/drivers/soc/intc/builtin.a: $(target-kernel-drivers-soc-intc)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/intc/builtin.a
