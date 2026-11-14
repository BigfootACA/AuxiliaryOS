target-user-uefi-dxe-load-base += $(O)/user/uefi-dxe-load/dxe.c.o
target-user-uefi-dxe-load-base += $(O)/user/efi/client.c.o
target-user-uefi-dxe-load-core += $(target-user-uefi-dxe-load-base)
target-user-uefi-dxe-load-core += $(O)/user/uefi-dxe-load/ui.c.o

target-flags-user-uefi-dxe-load += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-uefi-dxe-load += $(O)/user/uefi-dxe-load/main.c.o
target-user-uefi-dxe-load += $(target-user-uefi-dxe-load-core)
target-user-uefi-dxe-load += $(O)/user/gui/desktop-entry.c.o
target-user-uefi-dxe-load += $(O)/user/app-title.c.o
target-user-uefi-dxe-load += $(O)/user/libgui.so
target-user-uefi-dxe-load += $(O)/user/liblvgl.so

# The selftest compiles ui.c again through tests/ui.c, so it can count the job
# allocations that a start refused for want of a reaper must not make.
target-flags-user-uefi-dxe-load-tests += -DUEFI_DXE_LOAD_TEST
$(O)/user/uefi-dxe-load/tests/ui.c.o $(O)/user/ktests/obj/user/uefi-dxe-load/tests/ui.c.o: $(TOPDIR)/user/uefi-dxe-load/ui.c

$(O)/user/uefi-dxe-load.elf: $(target-user-uefi-dxe-load)
target-user += $(O)/user/uefi-dxe-load.stripped.elf

target-user-uefi-dxe-load-selftest += $(O)/user/uefi-dxe-load/tests/selftest.c.o
target-user-uefi-dxe-load-selftest += $(O)/user/uefi-dxe-load/tests/ui-selftest.c.o
target-user-uefi-dxe-load-selftest += $(O)/user/uefi-dxe-load/tests/ui.c.o
target-user-uefi-dxe-load-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-uefi-dxe-load-selftest += $(target-user-uefi-dxe-load-base)
target-user-uefi-dxe-load-selftest += $(O)/user/libgui.so
target-user-uefi-dxe-load-selftest += $(O)/user/liblvgl.so

$(O)/user/uefi-dxe-load-selftest.elf: $(target-user-uefi-dxe-load-selftest)

uefi-dxe-load-selftest: $(O)/user/uefi-dxe-load-selftest.elf
.PHONY: uefi-dxe-load-selftest
