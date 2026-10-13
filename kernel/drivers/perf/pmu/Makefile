ifeq ($(ARCH),arm64)
include $(TOPDIR)/kernel/drivers/perf/pmu/armv8-pmu/Makefile
target-kernel-drivers-perf-pmu += $(target-kernel-drivers-perf-pmu-armv8-pmu)
else ifeq ($(ARCH),arm)
include $(TOPDIR)/kernel/drivers/perf/pmu/arm_v7_pmu/Makefile
target-kernel-drivers-perf-pmu += $(target-kernel-drivers-perf-pmu-arm_v7_pmu)
endif
$(O)/kernel/drivers/perf/pmu/builtin.a: $(target-kernel-drivers-perf-pmu)
target-kernel-drivers-perf += $(O)/kernel/drivers/perf/pmu/builtin.a
