target-user-file-manager += $(O)/user/file-manager/path.c.o
target-user-file-manager += $(O)/user/file-manager/model.c.o
target-user-file-manager += $(O)/user/file-manager/controller.c.o
target-user-file-manager += $(O)/user/file-manager/operations.c.o
target-user-file-manager += $(O)/user/file-manager/posix-backend.c.o
target-user-file-manager += $(O)/user/file-manager/render.c.o
target-user-file-manager += $(O)/user/file-manager/input.c.o
target-user-file-manager += $(O)/user/file-manager/accessibility.c.o

$(O)/user/file-manager/builtin.a: $(target-user-file-manager)

target-flags-user-file-manager += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-file-manager-app += $(O)/user/file-manager/lvgl-main.c.o
$(O)/user/file-manager.elf: \
	$(target-user-file-manager-app) \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so
target-user += $(O)/user/file-manager.stripped.elf

target-user-file-manager-selftest += $(O)/user/file-manager/tests/main.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/path-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/model-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/controller-selftest.c.o
$(O)/user/file-manager-selftest.elf: \
	$(target-user-file-manager-selftest) \
	$(O)/user/file-manager/builtin.a \
	$(O)/user/app-launcher/builtin.a \
	$(O)/user/gui/builtin.a

file-manager-selftest: $(O)/user/file-manager-selftest.elf
.PHONY: file-manager-selftest
