target-user-registry-editor-core += $(O)/user/registry-editor/ui.c.o
target-user-registry-editor-core += $(target-user-regedit-core)
target-user-registry-editor-core += $(O)/user/registry-editor/model.c.o

target-flags-user-registry-editor += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/user \
	-I$(TOPDIR)/libs/hivex/include \
	-I$(TOPDIR)/user/regedit \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-registry-editor += $(O)/user/registry-editor/main.c.o
target-user-registry-editor += $(target-user-registry-editor-core)
target-user-registry-editor += $(O)/user/libgui.so
target-user-registry-editor += $(O)/user/liblvgl.so
target-user-registry-editor += $(O)/user/libhivex.so

$(O)/user/registry-editor.elf: $(target-user-registry-editor)
target-user += $(O)/user/registry-editor.stripped.elf

target-user-registry-editor-selftest += $(O)/user/registry-editor/tests/selftest.c.o
target-user-registry-editor-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-registry-editor-selftest += $(O)/user/gui/tests/hive-fixture.c.o
target-user-registry-editor-selftest += $(target-user-registry-editor-core)
target-user-registry-editor-selftest += $(O)/user/libgui.so
target-user-registry-editor-selftest += $(O)/user/liblvgl.so
target-user-registry-editor-selftest += $(O)/user/libhivex.so
target-flags-user-registry-editor-tests-selftest.c.o += -I$(TOPDIR)/libs/hivex/include
target-flags-user-gui-tests-hive-fixture.c.o += -I$(TOPDIR)/libs/hivex/include

$(O)/user/registry-editor-selftest.elf: $(target-user-registry-editor-selftest)

registry-editor-selftest: $(O)/user/registry-editor-selftest.elf
.PHONY: registry-editor-selftest
