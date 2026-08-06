ifeq ($(ARCH),arm64)
target-kernel-drivers-pmu += $(O)/kernel/drivers/pmu/armv8-pmu.c.o
else ifeq ($(ARCH),arm)
target-kernel-drivers-pmu += $(O)/kernel/drivers/pmu/arm_v7_pmu.c.o
endif
$(O)/kernel/drivers/pmu/builtin.a: $(target-kernel-drivers-pmu)
target-kernel-drivers += $(O)/kernel/drivers/pmu/builtin.a
