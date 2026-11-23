target-flags-user-widget-activity += -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl -I$(TOPDIR)/libs/lvgl/src
target-user-widget-core := $(addprefix $(O)/user/widget-activity/,service.c.o options.c.o window.c.o)
target-user-desktopd += $(target-user-widget-core) $(O)/user/widget-activity/main.c.o
$(O)/user/portal-selftest.elf: $(target-user-widget-core) $(O)/user/widget-activity/tests/file-compat.c.o
