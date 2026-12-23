target-user-text-editor-core += $(O)/user/text-editor/model.c.o
target-user-text-editor-core += $(O)/user/text-editor/history.c.o
target-user-text-editor-core += $(O)/user/text-editor/document.c.o
target-user-text-editor-core += $(O)/user/text-editor/prompt.c.o
target-user-text-editor-core += $(O)/user/text-editor/search.c.o
target-user-text-editor-core += $(O)/user/text-editor/application.c.o
target-user-text-editor-core += $(O)/user/text-editor/labels.c.o
target-user-text-editor-core += $(O)/user/text-editor/posix-backend.c.o
target-user-text-editor-core += $(O)/user/text-editor/surface.c.o
target-user-text-editor-core += $(O)/user/text-editor/ui.c.o

target-flags-user-text-editor += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-text-editor += $(O)/user/text-editor/main.c.o
target-user-text-editor += $(target-user-text-editor-core)
target-user-text-editor += $(O)/user/libgui.so
target-user-text-editor += $(O)/user/liblvgl.so

$(O)/user/text-editor.elf: $(target-user-text-editor)
target-user += $(O)/user/text-editor.stripped.elf

target-user-text-editor-selftest += $(O)/user/text-editor/tests/main.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/mock.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/model-selftest.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/document-selftest.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/prompt-selftest.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/window-selftest.c.o
target-user-text-editor-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/save-selftest.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/atomic-save.c.o
target-user-text-editor-selftest += $(target-user-text-editor-core)
target-user-text-editor-selftest += $(O)/user/libgui.so
target-user-text-editor-selftest += $(O)/user/liblvgl.so

$(O)/user/text-editor-selftest.elf: $(target-user-text-editor-selftest)

text-editor-selftest: $(O)/user/text-editor-selftest.elf
.PHONY: text-editor-selftest
