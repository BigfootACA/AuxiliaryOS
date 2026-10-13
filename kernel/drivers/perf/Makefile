include $(TOPDIR)/kernel/drivers/perf/pmu/Makefile
target-kernel-drivers-perf += $(O)/kernel/drivers/perf/core.c.o
target-kernel-drivers-perf += $(O)/kernel/drivers/perf/syscall.c.o
$(O)/kernel/drivers/perf/builtin.a: $(target-kernel-drivers-perf)
target-kernel-drivers += $(O)/kernel/drivers/perf/builtin.a
