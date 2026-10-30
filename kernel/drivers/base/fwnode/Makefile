target-kernel-drivers-base-fwnode += $(O)/kernel/drivers/base/fwnode/core.c.o
target-kernel-drivers-base-fwnode += $(O)/kernel/drivers/base/fwnode/of.c.o
target-kernel-drivers-base-fwnode += $(O)/kernel/drivers/base/fwnode/acpi.c.o
target-flags-kernel-drivers-base-fwnode-acpi.c.o += \
	$(acpica-common-flags) \
	-Wno-unused-parameter \
	-Wno-unused-function \
	-Wno-unused-but-set-variable
$(O)/kernel/drivers/base/fwnode/builtin.a: $(target-kernel-drivers-base-fwnode)
target-kernel-drivers-base += $(O)/kernel/drivers/base/fwnode/builtin.a
