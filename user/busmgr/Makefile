target-user-busmgr-core += $(O)/user/busmgr/model.c.o
target-user-busmgr-core += $(O)/user/busmgr/view.c.o
target-user-busmgr-core += $(O)/user/busmgr/ui.c.o
target-user-busmgr-core += $(O)/user/busmgr/selftest.c.o
target-user-busmgr-core += $(O)/user/busctl/value.c.o

target-flags-user-busmgr += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/user/busctl \
	-I$(TOPDIR)/libs/cjson/upstream \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-busmgr += $(O)/user/busmgr/main.c.o
target-user-busmgr += $(target-user-busmgr-core)
target-user-busmgr += $(O)/user/libgui.so
target-user-busmgr += $(O)/user/liblvgl.so
target-user-busmgr += $(O)/user/libcjson.so

$(O)/user/busmgr.elf: $(target-user-busmgr)
target-user += $(O)/user/busmgr.stripped.elf
