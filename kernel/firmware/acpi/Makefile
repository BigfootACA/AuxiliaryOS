include $(TOPDIR)/kernel/firmware/acpi/aml/Makefile
ifneq ($(CONFIG_QCOM_SOC),)
target-kernel += $(O)/kernel/firmware/acpi/supply-ready.c.o
endif
include $(TOPDIR)/kernel/firmware/acpi/input/Makefile
ifneq ($(filter riscv64 riscv32,$(ARCH)),)
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/riscv-compat.c.o
else
include $(TOPDIR)/kernel/firmware/acpi/arm/Makefile
endif
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/source.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/snapshot.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/materialize.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/boot.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/set.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/assemble.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/resources.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/description.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/description-check.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/description-drivers.c.o
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/object.c.o
$(O)/kernel/firmware/acpi/builtin.a: $(target-kernel-firmware-acpi)
target-kernel += $(O)/kernel/firmware/acpi/builtin.a
