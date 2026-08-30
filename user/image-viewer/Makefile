target-user-image-viewer += $(O)/user/image-viewer/image.c.o
target-user-image-viewer += $(O)/user/image-viewer/bmp.c.o
target-user-image-viewer += $(O)/user/image-viewer/pnm.c.o
target-user-image-viewer += $(O)/user/image-viewer/model.c.o
target-user-image-viewer += $(O)/user/image-viewer/posix-backend.c.o
target-user-image-viewer += $(O)/user/image-viewer/layout.c.o
target-user-image-viewer += $(O)/user/image-viewer/render.c.o
target-user-image-viewer += $(O)/user/image-viewer/input.c.o
target-user-image-viewer += $(O)/user/image-viewer/accessibility.c.o

$(O)/user/image-viewer/builtin.a: $(target-user-image-viewer)

target-flags-user-image-viewer += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-image-viewer-app += $(O)/user/image-viewer/lvgl-main.c.o
$(O)/user/image-viewer.elf: \
	$(target-user-image-viewer-app) \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so
target-user += $(O)/user/image-viewer.stripped.elf

target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/main.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/mock.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/decoder-selftest.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/model-selftest.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/input-selftest.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/render-selftest.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/accessibility-selftest.c.o
$(O)/user/image-viewer-selftest.elf: \
	$(target-user-image-viewer-selftest) \
	$(O)/user/image-viewer/builtin.a \
	$(O)/user/gui/builtin.a

image-viewer-selftest: $(O)/user/image-viewer-selftest.elf
.PHONY: image-viewer-selftest
