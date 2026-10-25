# Driver ACPI parts are shared by the kernel and the DTB host tool.
driver-acpi-sources :=

ifeq ($(ACPI_DT_HOST),1)
driver-acpi-sources += $(wildcard kernel/drivers/base/acpi/dt/qcom/*.c)
.PHONY: acpi-sources
acpi-sources:
	@printf '%s\n' $(driver-acpi-sources)
else
target-kernel-drivers += $(addprefix $(O)/,$(addsuffix .o,$(driver-acpi-sources)))
$(foreach src,$(driver-acpi-sources),$(eval target-flags-$(subst /,-,$(src)).o += -Wno-unused-parameter))
endif
