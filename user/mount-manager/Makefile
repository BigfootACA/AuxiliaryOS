target-user-mount-manager-core += $(O)/user/mount-manager/model.c.o
target-user-mount-manager-core += $(O)/user/mount-manager/surface.c.o
target-user-mount-manager-core += $(O)/user/mount-manager/ui.c.o
target-user-mount-manager-core += $(O)/user/toolbox/mount_table.c.o

target-flags-user-mount-manager += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-I$(TOPDIR)/user/toolbox

target-user-mount-manager += $(O)/user/mount-manager/main.c.o
target-user-mount-manager += $(target-user-mount-manager-core)
target-user-mount-manager += $(O)/user/libgui.so
target-user-mount-manager += $(O)/user/liblvgl.so

$(O)/user/mount-manager.elf: $(target-user-mount-manager)
target-user += $(O)/user/mount-manager.stripped.elf

target-user-mount-manager-selftest += $(O)/user/mount-manager/tests/selftest.c.o
target-user-mount-manager-selftest += $(O)/user/mount-manager/model.c.o
target-user-mount-manager-selftest += $(O)/user/mount-manager/surface.c.o
target-user-mount-manager-selftest += $(O)/user/toolbox/mount_table.c.o

$(O)/user/mount-manager-selftest.elf: $(target-user-mount-manager-selftest)

mount-manager-selftest: $(O)/user/mount-manager-selftest.elf
.PHONY: mount-manager-selftest
