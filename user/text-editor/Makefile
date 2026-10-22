target-user-text-editor += $(O)/user/text-editor/model.c.o
target-user-text-editor += $(O)/user/text-editor/history.c.o
target-user-text-editor += $(O)/user/text-editor/document.c.o
target-user-text-editor += $(O)/user/text-editor/prompt.c.o
target-user-text-editor += $(O)/user/text-editor/search.c.o
target-user-text-editor += $(O)/user/text-editor/application.c.o
target-user-text-editor += $(O)/user/text-editor/keyboard.c.o
target-user-text-editor += $(O)/user/text-editor/layout.c.o
target-user-text-editor += $(O)/user/text-editor/input.c.o
target-user-text-editor += $(O)/user/text-editor/render.c.o
target-user-text-editor += $(O)/user/text-editor/posix-backend.c.o
target-user-text-editor += $(O)/user/text-editor/accessibility.c.o

$(O)/user/text-editor/builtin.a: $(target-user-text-editor)

target-flags-user-text-editor-lvgl-main.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

# The window is LVGL's: the document model and its prompts come from the core,
# and no canvas archive whose copies would take over libgui.so's own calls.
target-user-text-editor-app += $(O)/user/text-editor/lvgl-main.c.o
target-user-text-editor-app += $(O)/user/text-editor/model.c.o
target-user-text-editor-app += $(O)/user/text-editor/history.c.o
target-user-text-editor-app += $(O)/user/text-editor/document.c.o
target-user-text-editor-app += $(O)/user/text-editor/prompt.c.o
target-user-text-editor-app += $(O)/user/text-editor/search.c.o
target-user-text-editor-app += $(O)/user/text-editor/application.c.o
target-user-text-editor-app += $(O)/user/text-editor/layout.c.o
target-user-text-editor-app += $(O)/user/text-editor/posix-backend.c.o
$(O)/user/text-editor.elf: \
	$(target-user-text-editor-app) \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so
target-user += $(O)/user/text-editor.stripped.elf

target-user-text-editor-selftest += $(O)/user/text-editor/tests/main.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/mock.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/model-selftest.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/document-selftest.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/prompt-selftest.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/input-selftest.c.o
target-user-text-editor-selftest += $(O)/user/text-editor/tests/accessibility-selftest.c.o
$(O)/user/text-editor-selftest.elf: \
	$(target-user-text-editor-selftest) \
	$(O)/user/text-editor/builtin.a \
	$(O)/user/gui/builtin.a

text-editor-selftest: $(O)/user/text-editor-selftest.elf
.PHONY: text-editor-selftest
