target-user-file-manager += $(O)/user/file-manager/path.c.o
target-user-file-manager += $(O)/user/file-manager/model.c.o
target-user-file-manager += $(O)/user/file-manager/controller.c.o
target-user-file-manager += $(O)/user/file-manager/operations.c.o
target-user-file-manager += $(O)/user/file-manager/prompt.c.o
target-user-file-manager += $(O)/user/file-manager/posix-backend.c.o
target-user-file-manager += $(O)/user/file-manager/posix-tree.c.o
target-user-file-manager += $(O)/user/file-tree.c.o
target-user-file-manager += $(O)/user/file-manager/surface.c.o
target-user-file-manager += $(O)/user/file-manager/ui.c.o
target-user-file-manager += $(O)/user/file-manager/chooser.c.o

$(O)/user/file-manager/builtin.a: $(target-user-file-manager)

target-flags-user-file-manager += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-file-manager-app += $(O)/user/file-manager/main.c.o
target-user-file-manager-app += $(O)/user/file-manager/builtin.a
# Not the canvas archive: a second copy of the preferences, locale or FreeType
# in the program would take over libgui.so's own calls to them.
$(O)/user/file-manager.elf: \
	$(target-user-file-manager-app) \
	$(O)/user/app-launcher/builtin.a \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so \
	$(O)/user/libmime.so
target-user += $(O)/user/file-manager.stripped.elf

target-user-file-manager-selftest += $(O)/user/file-manager/tests/main.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/path-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/model-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/controller-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/posix-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/window-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/chooser-selftest.c.o
target-user-file-manager-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/listing-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/tests/transfer-selftest.c.o
target-user-file-manager-selftest += $(O)/user/file-manager/listing.c.o
target-user-file-manager-selftest += $(O)/user/libscript.so
target-flags-user-file-manager-tests-transfer-selftest.c.o += \
	-I$(TOPDIR)/user -I$(TOPDIR)/user/file-manager
$(O)/user/file-manager-selftest.elf: \
	$(target-user-file-manager-selftest) \
	$(O)/user/file-manager/builtin.a \
	$(O)/user/app-launcher/builtin.a \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so \
	$(O)/user/libmime.so

file-manager-selftest: $(O)/user/file-manager-selftest.elf
.PHONY: file-manager-selftest
