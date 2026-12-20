target-flags-user-framework-demo += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-framework-demo += $(O)/user/framework-demo/main.c.o
target-user-framework-demo += $(O)/user/libgui.so $(O)/user/liblvgl.so

$(O)/user/framework-demo.elf: $(target-user-framework-demo)
framework-demo: $(O)/user/framework-demo.elf
.PHONY: framework-demo
