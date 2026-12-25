target-user-acpi-core += $(O)/user/acpi/table.c.o
target-user-acpi-core += $(O)/user/acpi/bus.c.o
target-user-acpi-core += $(O)/user/acpi/ui.c.o
target-user-acpi-core += $(O)/user/atomic-write.c.o

target-flags-user-acpi += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-acpi += $(O)/user/acpi/main.c.o
target-user-acpi += $(target-user-acpi-core)
target-user-acpi += $(O)/user/gui/desktop-entry.c.o
target-user-acpi += $(O)/user/app-title.c.o
target-user-acpi += $(O)/user/libgui.so
target-user-acpi += $(O)/user/liblvgl.so

$(O)/user/acpi.elf: $(target-user-acpi)
target-user += $(O)/user/acpi.stripped.elf

target-user-acpi-selftest += $(O)/user/acpi/tests/selftest.c.o
target-user-acpi-selftest += $(O)/user/acpi/tests/replace.c.o
target-user-acpi-selftest += $(O)/user/acpi/table.c.o
target-user-acpi-selftest += $(O)/user/acpi/bus.c.o
target-user-acpi-selftest += $(O)/user/atomic-write.c.o

$(O)/user/acpi-selftest.elf: $(target-user-acpi-selftest)

acpi-selftest: $(O)/user/acpi-selftest.elf
.PHONY: acpi-selftest
