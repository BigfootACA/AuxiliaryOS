# LVGL flags shared by production GUI apps.
lvgl-app-flags := \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

lvgl-app-libs := \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so
