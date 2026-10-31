target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/core.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/interpreter.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/region.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/namespace.c.o
target-flags-kernel-firmware-acpi-input-interpreter.c.o += \
	$(acpica-common-flags) \
	-Wno-unused-parameter \
	-Wno-unused-function \
	-Wno-unused-but-set-variable
target-flags-kernel-firmware-acpi-input-namespace.c.o += \
	$(acpica-common-flags) \
	-Wno-unused-parameter \
	-Wno-unused-function \
	-Wno-unused-but-set-variable
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/tables/fadt.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/tables/madt.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/tables/gtdt.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/tables/spcr.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/tables/dbg2.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/tables/mcfg.c.o
ifeq ($(ARCH),arm64)
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/arch/arm64/madt.c.o
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/arch/arm64/platform.c.o
else ifneq ($(filter riscv64 riscv32,$(ARCH)),)
target-kernel-firmware-acpi-input += $(O)/kernel/firmware/acpi/input/arch/riscv/platform.c.o
endif
$(O)/kernel/firmware/acpi/input/builtin.a: $(target-kernel-firmware-acpi-input)
target-kernel-firmware-acpi += $(O)/kernel/firmware/acpi/input/builtin.a
