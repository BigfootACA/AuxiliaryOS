target-user-confmgr-core += $(O)/user/confmgr/model.c.o
target-user-confmgr-core += $(O)/user/confmgr/ui.c.o

target-flags-user-confmgr += \
	-I$(TOPDIR)/libs/cjson/upstream \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-confmgr += $(O)/user/confmgr/main.c.o
target-user-confmgr += $(target-user-confmgr-core)
target-user-confmgr += $(O)/user/libgui.so
target-user-confmgr += $(O)/user/liblvgl.so
target-user-confmgr += $(O)/user/libconf.so
target-user-confmgr += $(O)/user/libcjson.so

$(O)/user/confmgr.elf: $(target-user-confmgr)
target-user += $(O)/user/confmgr.stripped.elf

target-user-confmgr-selftest += $(O)/user/confmgr/tests/selftest.c.o
target-user-confmgr-selftest += $(O)/user/confmgr/model.c.o
target-user-confmgr-selftest += $(O)/user/libconf.so
target-user-confmgr-selftest += $(O)/user/libcjson.so

$(O)/user/confmgr-selftest.elf: $(target-user-confmgr-selftest)
target-user += $(O)/user/confmgr-selftest.stripped.elf

confmgr-selftest: $(O)/user/confmgr-selftest.elf
.PHONY: confmgr-selftest

target-user-confmgr-drop += $(O)/user/confmgr/tests/drop.c.o
$(O)/user/confmgr-drop.elf: $(target-user-confmgr-drop)
target-user += $(O)/user/confmgr-drop.stripped.elf

confmgr-drop: $(O)/user/confmgr-drop.elf
.PHONY: confmgr-drop
