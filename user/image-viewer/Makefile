target-user-image-viewer-core += $(O)/user/image-viewer/image.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/bmp.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/pnm.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/png.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/jpeg.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/model.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/posix-backend.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/keyboard.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/canvas.c.o
target-user-image-viewer-core += $(O)/user/image-viewer/ui.c.o

# The PNG and JPEG decoders are LVGL's own, which liblvgl.so carries.
target-flags-user-image-viewer += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-I$(TOPDIR)/libs/lvgl/src/libs/lodepng \
	-I$(TOPDIR)/libs/lvgl/src/libs/tjpgd

target-user-image-viewer += $(O)/user/image-viewer/main.c.o
target-user-image-viewer += $(target-user-image-viewer-core)
target-user-image-viewer += $(O)/user/libgui.so
target-user-image-viewer += $(O)/user/liblvgl.so

$(O)/user/image-viewer.elf: $(target-user-image-viewer)
target-user += $(O)/user/image-viewer.stripped.elf

target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/main.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/mock.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/decoder-selftest.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/fixtures.S.o
$(O)/user/image-viewer/tests/fixtures.S.o $(O)/user/ktests/obj/user/image-viewer/tests/fixtures.S.o: \
	$(TOPDIR)/user/image-viewer/tests/fixtures/rgba.png \
	$(TOPDIR)/user/image-viewer/tests/fixtures/red.jpg
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/model-selftest.c.o
target-user-image-viewer-selftest += $(O)/user/image-viewer/tests/window-selftest.c.o
target-user-image-viewer-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-image-viewer-selftest += $(target-user-image-viewer-core)
target-user-image-viewer-selftest += $(O)/user/libgui.so
target-user-image-viewer-selftest += $(O)/user/liblvgl.so

$(O)/user/image-viewer-selftest.elf: $(target-user-image-viewer-selftest)

image-viewer-selftest: $(O)/user/image-viewer-selftest.elf
.PHONY: image-viewer-selftest
