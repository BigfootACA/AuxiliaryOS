target-kernel-drivers-soc-intc-gic-v3 += $(O)/kernel/drivers/soc/intc/gic-v3/registration.c.o
ifeq ($(ARCH),arm64)
target-kernel-drivers-soc-intc-gic-v3 += $(O)/kernel/drivers/soc/intc/gic-v3/boot-memory.c.o
target-kernel-drivers-soc-intc-gic-v3 += $(O)/kernel/drivers/soc/intc/gic-v3/controller.c.o
target-kernel-drivers-soc-intc-gic-v3 += $(O)/kernel/drivers/soc/intc/gic-v3/lifecycle.c.o
else
target-kernel-drivers-soc-intc-gic-v3 += $(O)/kernel/drivers/soc/intc/gic-v3/fallback.c.o
endif
