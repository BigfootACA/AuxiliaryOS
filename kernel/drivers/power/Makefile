include $(TOPDIR)/kernel/drivers/power/supply/Makefile
include $(TOPDIR)/kernel/drivers/power/regulator/Makefile
include $(TOPDIR)/kernel/drivers/power/reset/Makefile
include $(TOPDIR)/kernel/drivers/power/reboot/Makefile
include $(TOPDIR)/kernel/drivers/power/pmdomain/Makefile
include $(TOPDIR)/kernel/drivers/power/opp/Makefile
target-kernel-drivers-power += $(O)/kernel/drivers/power/wakeup.c.o
target-kernel-drivers-power += $(O)/kernel/drivers/power/suspend.c.o
target-kernel-drivers-power += $(O)/kernel/drivers/power/suspend-bus.c.o
target-kernel-drivers-power += $(O)/kernel/drivers/power/sequencing/core.c.o
$(O)/kernel/drivers/power/builtin.a: $(target-kernel-drivers-power)
target-kernel-drivers += $(O)/kernel/drivers/power/builtin.a
