ifneq ($(filter arm arm64,$(ARCH)),)
include $(TOPDIR)/kernel/drivers/soc/coresight/core/Makefile
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/core/builtin.a
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/funnel.c.o
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/replicator.c.o
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/tmc.c.o
include $(TOPDIR)/kernel/drivers/soc/coresight/etm4x/Makefile
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/etm4x/builtin.a
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/cti.c.o
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/stm.c.o
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/tpda.c.o
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/tpdm.c.o
target-kernel-drivers-soc-coresight += $(O)/kernel/drivers/soc/coresight/cpu-debug.c.o
endif

$(O)/kernel/drivers/soc/coresight/builtin.a: $(target-kernel-drivers-soc-coresight)
target-kernel-drivers-soc += $(O)/kernel/drivers/soc/coresight/builtin.a
