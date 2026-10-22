target-user-gui += $(O)/user/gui/geometry.c.o
target-user-gui += $(O)/user/gui/activity.c.o
target-user-gui += $(O)/user/gui/canvas.c.o
target-user-gui += $(O)/user/gui/font.c.o
target-user-gui += $(O)/user/gui/utf8.c.o
target-user-gui += $(O)/user/gui/font-freetype.c.o
target-user-gui += $(O)/user/gui/font-i18n.c.o
target-user-gui += $(O)/user/gui/fonts/liberation_mono_lat_ttf.c.o
target-user-gui += $(O)/user/gui/fonts/liberation_sans_lat_ttf.c.o
target-user-gui += $(target-libs-freetype2)
target-user-gui += $(O)/libs/freetype2/src/base/ftsystem.c.o
target-user-gui += $(O)/user/gui/layout.c.o
target-user-gui += $(O)/user/gui/theme.c.o
target-user-gui += $(O)/user/gui/style.c.o
target-user-gui += $(O)/user/gui/style-draw.c.o
target-user-gui += $(O)/user/gui/icon-client.c.o
target-user-gui += $(O)/user/gui/image-client.c.o
# icon-client talks to the manager, so the archive carries the client with it.
target-user-gui += $(O)/user/gui/wm-client.c.o
target-user-gui += $(O)/user/gui/control.c.o
target-user-gui += $(O)/user/gui/accessibility.c.o
target-user-gui += $(O)/user/gui/text-edit.c.o
target-user-gui += $(O)/user/gui/scroll.c.o
target-user-gui += $(O)/user/gui/scroll-input.c.o
target-user-gui += $(O)/user/gui/list.c.o
target-user-gui += $(O)/user/gui/menu.c.o
target-user-gui += $(O)/user/gui/dialog.c.o
target-user-gui += $(O)/user/gui/terminal.c.o
target-user-gui += $(O)/user/gui/terminal-parser.c.o
target-user-gui += $(O)/user/gui/terminal-render.c.o
target-user-gui += $(O)/user/gui/window-client.c.o
target-user-gui += $(O)/user/gui/bus.c.o
target-user-gui += $(O)/user/gui/session.c.o
target-user-gui += $(O)/user/gui/shell-prefs.c.o
target-user-gui += $(O)/user/gui/i18n.c.o
target-user-gui += $(O)/user/gui/i18n-catalog.c.o

$(O)/user/gui/builtin.a: $(target-user-gui)
target-user += $(O)/user/gui/builtin.a

target-user-gui-lvgl += $(O)/user/gui/lvgl-window.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-accessibility.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-evdev.c.o
target-user-gui-lvgl += $(O)/user/gui/activity.c.o
target-user-gui-lvgl += $(O)/user/gui/theme.c.o
target-user-gui-lvgl += $(O)/user/gui/style.c.o
target-user-gui-lvgl += $(O)/user/gui/image.c.o
target-user-gui-lvgl += $(O)/user/gui/image-raster.c.o
target-user-gui-lvgl += $(target-libs-nanosvg)
target-user-gui-lvgl += $(O)/user/gui/wm-client.c.o
target-user-gui-lvgl += $(O)/user/gui/image-client.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-app-host.c.o
target-user-gui-lvgl += $(O)/user/gui/shell-prefs.c.o
target-user-gui-lvgl += $(O)/user/gui/i18n.c.o
target-user-gui-lvgl += $(O)/user/gui/i18n-catalog.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-fonts.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-material.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-material-widgets.c.o
target-user-gui-lvgl += $(O)/user/gui/utf8.c.o
target-user-gui-lvgl += $(O)/user/gui/accessibility.c.o
target-user-gui-lvgl += $(O)/user/gui/window-client.c.o
target-user-gui-lvgl += $(O)/user/gui/bus.c.o
target-user-gui-lvgl += $(O)/user/gui/session.c.o
target-user-gui-lvgl += $(O)/user/gui/geometry.c.o
target-user-gui-lvgl += $(O)/user/gui/scroll-input.c.o
# The model of a list's scroll and an edited line, for front ends that keep
# their state in these and draw with LVGL; scroll.c's own drawing needs canvas.c.
target-user-gui-lvgl += $(O)/user/gui/scroll.c.o
target-user-gui-lvgl += $(O)/user/gui/canvas.c.o
target-user-gui-lvgl += $(O)/user/gui/text-edit.c.o
target-user-gui-lvgl += $(O)/user/gui/fonts/liberation_mono_lat_ttf.c.o
# The terminal's screen model and escape parser; its cell drawing needs canvas fonts.
target-user-gui-lvgl += $(O)/user/gui/terminal.c.o
target-user-gui-lvgl += $(O)/user/gui/terminal-parser.c.o
target-flags-user-gui-image.c.o += -I$(TOPDIR)/libs/nanosvg/src
# stb_image is third-party code; its own style is not held to the project's warnings.
# The GIF loader keeps its 32 KiB LZW table on the stack (thread default 256 KiB),
# so like FreeType's smooth.c it is built outside LTO with a matching stack bound.
target-flags-user-gui-image-raster.c.o += -I$(TOPDIR)/libs/stb -Wno-unused-function -Wno-cast-qual -Wno-sign-compare
target-flags-user-gui-image-raster.c.o += -fno-lto -Werror=stack-usage=40960
target-flags-user-gui += -fPIC
target-flags-user-gui-lvgl-window.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-lvgl-accessibility.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-lvgl-fonts.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-lvgl-material.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-lvgl-material-widgets.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-lvgl-evdev.c.o += \
	-I$(TOPDIR)/include
target-flags-user-gui-lvgl-app-host.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-font-i18n.c.o += \
	-I$(TOPDIR)/libs/freetype2/include
target-flags-user-gui-font-freetype.c.o += \
	-I$(TOPDIR)/libs/freetype2/include

target-flags-user-libgui.so += \
	-Wl,-soname,libgui.so \
	-Wl,--hash-style=sysv

$(O)/user/libgui.so: $(target-user-gui-lvgl) $(O)/user/liblvgl.so $(O)/user/libc.so
target-user += $(O)/user/libgui.stripped.so

target-user-gui-selftest += $(O)/user/gui/tests/selftest.c.o
target-user-gui-selftest += $(O)/user/gui/tests/advanced.c.o
target-user-gui-selftest += $(O)/user/gui/tests/complex.c.o
$(O)/user/gui-selftest.elf: $(target-user-gui-selftest) $(O)/user/gui/builtin.a

gui-selftest: $(O)/user/gui-selftest.elf
.PHONY: gui-selftest

target-user-gui-lvgl-selftest += $(O)/user/gui/tests/lvgl-selftest.c.o
target-user-gui-lvgl-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-gui-lvgl-selftest += $(O)/user/libgui.so
target-user-gui-lvgl-selftest += $(O)/user/liblvgl.so

target-flags-user-gui-tests-lvgl-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/gui-lvgl-selftest.elf: $(target-user-gui-lvgl-selftest)
gui-lvgl-selftest: $(O)/user/gui-lvgl-selftest.elf
.PHONY: gui-lvgl-selftest

target-user-gui-freetype-selftest += $(O)/user/gui/tests/freetype-selftest.c.o
target-user-gui-freetype-selftest += $(O)/user/libgui.so
target-user-gui-freetype-selftest += $(O)/user/liblvgl.so

target-flags-user-gui-tests-freetype-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/gui-freetype-selftest.elf: $(target-user-gui-freetype-selftest)
gui-freetype-selftest: $(O)/user/gui-freetype-selftest.elf
.PHONY: gui-freetype-selftest

target-user-gui-shell-prefs-selftest += \
	$(O)/user/gui/tests/shell-prefs-selftest.c.o
target-user-gui-shell-prefs-selftest += $(O)/user/gui/shell-prefs.c.o
$(O)/user/gui-shell-prefs-selftest.elf: $(target-user-gui-shell-prefs-selftest)

gui-shell-prefs-selftest: $(O)/user/gui-shell-prefs-selftest.elf
.PHONY: gui-shell-prefs-selftest

target-user-gui-window-client-selftest += $(O)/user/gui/tests/window-client-selftest.c.o
target-user-gui-window-client-selftest += $(O)/user/gui/tests/window-fake.c.o
$(O)/user/gui-window-client-selftest.elf: $(target-user-gui-window-client-selftest) $(O)/user/gui/builtin.a

gui-window-client-selftest: $(O)/user/gui-window-client-selftest.elf
.PHONY: gui-window-client-selftest

target-user-gui-activity-selftest += $(O)/user/gui/tests/activity-selftest.c.o
target-user-gui-activity-selftest += $(O)/user/gui/activity.c.o

$(O)/user/gui-activity-selftest.elf: $(target-user-gui-activity-selftest)

gui-activity-selftest: $(O)/user/gui-activity-selftest.elf
.PHONY: gui-activity-selftest

target-user-gui-terminal-protocol-selftest += $(O)/user/gui/tests/terminal-protocol.c.o
$(O)/user/gui-terminal-protocol-selftest.elf: $(target-user-gui-terminal-protocol-selftest) $(O)/user/gui/builtin.a

gui-terminal-protocol-selftest: $(O)/user/gui-terminal-protocol-selftest.elf
.PHONY: gui-terminal-protocol-selftest

target-user-gui-accessibility-selftest += $(O)/user/gui/tests/accessibility-selftest.c.o
$(O)/user/gui-accessibility-selftest.elf: \
	$(target-user-gui-accessibility-selftest) \
	$(O)/user/gui/builtin.a

gui-accessibility-selftest: $(O)/user/gui-accessibility-selftest.elf
.PHONY: gui-accessibility-selftest

target-user-gui-i18n-selftest += $(O)/user/gui/tests/i18n-selftest.c.o
$(O)/user/gui-i18n-selftest.elf: \
	$(target-user-gui-i18n-selftest) \
	$(O)/user/gui/builtin.a \
	$(O)/user/liblvgl.so

gui-i18n-selftest: $(O)/user/gui-i18n-selftest.elf
.PHONY: gui-i18n-selftest
