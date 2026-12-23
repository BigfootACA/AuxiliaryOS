target-user-clipboard-core += $(O)/user/clipboard/model.c.o
target-user-clipboard-core += $(O)/user/clipboard/store.c.o
target-user-clipboard-core += $(O)/user/clipboard/ui.c.o

target-flags-user-clipboard += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-clipboard += $(O)/user/clipboard/main.c.o
target-user-clipboard += $(target-user-clipboard-core)
target-user-clipboard += $(O)/user/gui/desktop-entry.c.o
target-user-clipboard += $(O)/user/app-title.c.o
target-user-clipboard += $(O)/user/libgui.so
target-user-clipboard += $(O)/user/liblvgl.so
target-user-clipboard += $(O)/user/libconf.so

$(O)/user/clipboard.elf: $(target-user-clipboard)
target-user += $(O)/user/clipboard.stripped.elf

target-user-clipboard-selftest += $(O)/user/clipboard/tests/selftest.c.o
target-user-clipboard-selftest += $(O)/user/clipboard/model.c.o

$(O)/user/clipboard-selftest.elf: $(target-user-clipboard-selftest)

clipboard-selftest: $(O)/user/clipboard-selftest.elf
.PHONY: clipboard-selftest
