# Everything an application draws, it draws with LVGL; libgui.so is its window, models and services.
target-user-gui-lvgl += $(O)/user/gui/lvgl-window.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-dialog.c.o
target-user-gui-lvgl += $(O)/user/gui/file-chooser.c.o
target-user-gui-lvgl += $(O)/user/gui/task-context.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-gfx2d.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-accessibility.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-evdev.c.o
target-user-gui-lvgl += $(O)/user/gui/activity.c.o
target-user-gui-lvgl += $(O)/user/gui/motion-sample.c.o
target-user-gui-lvgl += $(O)/user/gui/motion-policy.c.o
target-user-gui-lvgl += $(O)/user/gui/motion.c.o
target-user-gui-lvgl += $(O)/user/gui/motion-adapter.c.o
target-user-gui-lvgl += $(O)/user/gui/widget-activity.c.o
target-user-gui-lvgl += $(O)/user/gui/theme.c.o
target-user-gui-lvgl += $(O)/user/gui/image.c.o
target-user-gui-lvgl += $(O)/user/gui/image-raster.c.o
target-user-gui-lvgl += $(O)/user/gui/image-pixels.c.o
target-user-gui-lvgl += $(target-libs-nanosvg)
target-user-gui-lvgl += $(O)/user/gui/wm-client.c.o
target-user-gui-lvgl += $(O)/user/gui/image-client.c.o
target-user-gui-lvgl += $(O)/user/gui/image-animation.c.o
target-user-gui-lvgl += $(O)/user/gui/gfx2d-client.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-app-host.c.o
target-user-gui-lvgl += $(O)/user/gui/shell-prefs.c.o
target-user-gui-lvgl += $(O)/user/gui/rotation-lock.c.o
target-user-gui-lvgl += $(O)/user/gui/safe-area.c.o
target-user-gui-lvgl += $(O)/user/gui/form-factor.c.o
target-user-gui-lvgl += $(O)/user/gui/tv-shell.c.o
target-user-gui-lvgl += $(O)/user/gui/window-configuration.c.o
target-user-gui-lvgl += $(O)/user/gui/wallpaper-client.c.o
target-user-gui-lvgl += $(O)/user/gui/live-wallpaper-client.c.o
target-user-gui-lvgl += $(O)/user/gui/gesture.c.o
target-user-gui-lvgl += $(O)/user/gui/watch-shell.c.o
target-user-gui-lvgl += $(O)/user/gui/safe-area.c.o
target-user-gui-lvgl += $(O)/user/gui/eink.c.o
target-user-gui-lvgl += $(O)/user/gui/watch-ambient.c.o
target-user-gui-lvgl += $(O)/user/gui/watch-ambient-lvgl.c.o
target-user-gui-lvgl += $(O)/user/gui/rotation-lock.c.o
target-user-gui-lvgl += $(O)/user/gui/tablet-shell.c.o
target-user-gui-lvgl += $(O)/user/gui/i18n.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-fonts.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-material.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-material-widgets.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-nav.c.o
target-user-gui-lvgl += $(O)/user/gui/css-parse.c.o
target-user-gui-lvgl += $(O)/user/gui/css-style.c.o
target-user-gui-lvgl += $(O)/user/gui/theme-pack.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-xml-base.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-xml-style.c.o
target-user-gui-lvgl += $(O)/user/gui/lvgl-xml.c.o
target-user-gui-lvgl += $(O)/user/gui/utf8.c.o
target-user-gui-lvgl += $(O)/user/gui/accessibility.c.o
target-user-gui-lvgl += $(O)/user/gui/window-client.c.o
target-user-gui-lvgl += $(O)/user/gui/bus.c.o
target-user-gui-lvgl += $(O)/user/gui/session.c.o
target-user-gui-lvgl += $(O)/user/gui/saved-state.c.o
target-user-gui-lvgl += $(O)/user/gui/geometry.c.o
target-user-gui-lvgl += $(O)/user/gui/scroll-input.c.o
target-user-gui-lvgl += $(O)/user/libimage.so
target-flags-user-libgui.so += -Wl,--gc-sections
# The model of an edited line, for front ends that keep their state in it.
target-user-gui-lvgl += $(O)/user/gui/text-edit.c.o
target-user-gui-lvgl += $(O)/user/gui/fonts/liberation_mono_lat_ttf.S.o
$(O)/user/gui/fonts/liberation_mono_lat_ttf.S.o: \
	$(TOPDIR)/user/gui/fonts/liberation_mono_lat.ttf
# The terminal's screen model and escape parser.
target-user-gui-lvgl += $(O)/user/gui/terminal.c.o
target-user-gui-lvgl += $(O)/user/gui/terminal-parser.c.o
target-user-gui-lvgl += $(O)/user/gui/resource-qualifier.c.o
target-flags-user-gui-image.c.o += -I$(TOPDIR)/libs/nanosvg/upstream/src
target-flags-user-gui-image-animation.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
# stb_image is third-party code; its own style is not held to the project's warnings.
# The GIF loader keeps its 32 KiB LZW table on the stack (thread default 256 KiB),
# so like FreeType's smooth.c it is built outside LTO with a matching stack bound.
target-flags-user-gui-image-raster.c.o += -I$(TOPDIR)/libs/stb/upstream -Wno-unused-function -Wno-cast-qual -Wno-sign-compare
target-flags-user-gui-image-raster.c.o += -fno-lto $(call stack-limit,40960)
target-flags-user-gui-image-raster.c.o += -isystem $(shell $(CC) -print-file-name=include)
target-flags-user-gui += -fPIC
ifeq ($(ARCH),arm64)
target-user-gui-lvgl += $(O)/user/gui/image-sve2.S.o
# libgui is user code on normal memory, as for LVGL.
target-flags-user-gui += -mno-strict-align
target-flags-libs-nanosvg += -mno-strict-align
endif
target-flags-user-gui-lvgl-window.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-lvgl-dialog.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-lvgl-gfx2d.c.o += \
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
target-flags-user-gui-lvgl-nav.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-css-parse.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-css-style.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-theme-pack.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-lvgl-xml-base.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-I$(TOPDIR)/libs/mxml
target-flags-user-gui-lvgl-xml-style.c.o += $(target-flags-user-gui-lvgl-xml-base.c.o)
target-flags-user-gui-lvgl-xml.c.o += $(target-flags-user-gui-lvgl-xml-base.c.o)
target-flags-user-gui-lvgl-evdev.c.o += \
	-I$(TOPDIR)/include
target-flags-user-gui-lvgl-app-host.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-watch-ambient-lvgl.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-flags-user-libgui.so += \
	-Wl,-soname,libgui.so \
	-Wl,--hash-style=sysv

$(O)/user/libgui.so: $(target-user-gui-lvgl) $(O)/user/libimage.so $(O)/user/liblvgl.so $(O)/user/libmxml.so $(O)/user/libconf.so $(O)/user/libc.so
target-user += $(O)/user/libgui.stripped.so

target-user-gui-script += $(O)/user/gui/lvgl-script-ui.c.o
target-flags-user-gui-script += -fPIC
target-flags-user-gui-lvgl-script-ui.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-libguiscript.so += \
	-Wl,-soname,libguiscript.so \
	-Wl,--hash-style=sysv
$(O)/user/libguiscript.so: $(target-user-gui-script) \
	$(O)/user/libgui.so $(O)/user/liblvgl.so $(O)/user/libmxml.so \
	$(O)/user/libscript.so $(O)/user/libconf.so $(O)/user/libc.so
target-user += $(O)/user/libguiscript.stripped.so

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

target-user-gui-motion-timeline += $(O)/user/gui/tests/motion-timeline.c.o
target-user-gui-motion-timeline += $(O)/user/gui/tests/motion-policy.c.o
target-user-gui-motion-timeline += $(O)/user/gui/tests/motion-timeline-main.c.o
target-user-gui-motion-timeline += $(O)/user/libgui.so
$(O)/user/gui-motion-timeline.elf: $(target-user-gui-motion-timeline)
gui-motion-timeline: $(O)/user/gui-motion-timeline.elf
.PHONY: gui-motion-timeline
target-user += $(O)/user/gui-motion-timeline.stripped.elf

target-user-desktop-motion-panel += $(O)/user/gui/tests/motion-adapter.c.o
target-user-desktop-motion-panel += $(O)/user/gui/tests/motion-adapter-main.c.o
target-user-desktop-motion-panel += $(O)/user/libgui.so
$(O)/user/desktop-motion-panel.elf: $(target-user-desktop-motion-panel)
desktop-motion-panel: $(O)/user/desktop-motion-panel.elf
.PHONY: desktop-motion-panel
target-user += $(O)/user/desktop-motion-panel.stripped.elf

target-user-gui-app-bar-selftest += $(O)/user/gui/tests/app-bar-selftest.c.o
target-user-gui-app-bar-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-gui-app-bar-selftest += $(O)/user/libgui.so
target-user-gui-app-bar-selftest += $(O)/user/liblvgl.so
target-user-gui-app-bar-selftest += $(O)/user/libconf.so

target-flags-user-gui-tests-app-bar-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/gui-app-bar-selftest.elf: $(target-user-gui-app-bar-selftest)
gui-app-bar-selftest: $(O)/user/gui-app-bar-selftest.elf
.PHONY: gui-app-bar-selftest
target-user += $(O)/user/gui-app-bar-selftest.stripped.elf

target-flags-user-gui-tests-app-dialog-selftest.c.o += \
	$(target-flags-user-gui-tests-app-bar-selftest.c.o)

target-user-gui-focus-selftest += $(O)/user/gui/tests/focus-selftest.c.o
target-user-gui-focus-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-gui-focus-selftest += $(O)/user/libgui.so
target-user-gui-focus-selftest += $(O)/user/liblvgl.so

target-flags-user-gui-tests-focus-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/ff-focus-buttons.elf: $(target-user-gui-focus-selftest)
target-user += $(O)/user/ff-focus-buttons.stripped.elf

ff-focus-buttons: $(O)/user/ff-focus-buttons.elf
.PHONY: ff-focus-buttons

target-user-gui-image-animation-selftest += $(O)/user/gui/tests/image-animation-selftest.c.o
target-user-gui-image-animation-selftest += $(O)/user/libgui.so
target-user-gui-image-animation-selftest += $(O)/user/liblvgl.so

target-flags-user-gui-tests-image-animation-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-flags-user-gui-tests-gfx2d-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
target-flags-user-gui-tests-uncached-selftest.c.o += \
	$(target-flags-user-gui-tests-gfx2d-selftest.c.o)
$(O)/user/gui-gfx2d-selftest.elf: $(O)/user/gui/tests/gfx2d-selftest.c.o \
	$(O)/user/gui/tests/uncached-selftest.c.o \
	$(O)/user/gui/tests/window-fake.c.o \
	$(O)/user/libgui.so $(O)/user/liblvgl.so
gui-gfx2d-selftest: $(O)/user/gui-gfx2d-selftest.elf
.PHONY: gui-gfx2d-selftest

target-flags-user-gui-tests-simd-reference.c.o += $(target-flags-libs-lvgl) -fno-tree-vectorize
target-flags-user-gui-tests-simd-selftest.c.o += $(target-flags-libs-lvgl)
target-flags-user-gui-tests-gfx2d-bench.c.o += $(target-flags-libs-lvgl)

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
target-user-gui-shell-prefs-selftest += $(O)/user/libconf.so

target-flags-user-gui-tests-shell-prefs-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-I$(TOPDIR)/libs/mxml

$(O)/user/gui-shell-prefs-selftest.elf: $(target-user-gui-shell-prefs-selftest)

gui-shell-prefs-selftest: $(O)/user/gui-shell-prefs-selftest.elf
.PHONY: gui-shell-prefs-selftest

target-user-gui-eink-selftest += $(O)/user/gui/tests/eink-selftest.c.o
target-user-gui-eink-selftest += $(O)/user/libgui.so
$(O)/user/ff-eink.elf: $(target-user-gui-eink-selftest)
target-user += $(O)/user/ff-eink.stripped.elf
ff-eink: $(O)/user/ff-eink.elf
.PHONY: ff-eink
target-user-gui-form-factor-selftest += \
	$(O)/user/gui/tests/form-factor-selftest.c.o
target-user-gui-form-factor-selftest += $(O)/user/gui/form-factor.c.o
$(O)/user/gui-form-factor-selftest.elf: $(target-user-gui-form-factor-selftest)

gui-form-factor-selftest: $(O)/user/gui-form-factor-selftest.elf
.PHONY: gui-form-factor-selftest

target-user-gui-stylus-selftest += $(O)/user/gui/tests/stylus-selftest.c.o
$(O)/user/gui-stylus-selftest.elf: $(target-user-gui-stylus-selftest)

gui-stylus-selftest: $(O)/user/gui-stylus-selftest.elf
.PHONY: gui-stylus-selftest

target-user-gui-rotation-selftest += \
	$(O)/user/gui/tests/rotation-selftest.c.o
target-user-gui-rotation-selftest += $(O)/user/gui/rotation-lock.c.o
$(O)/user/gui-rotation-selftest.elf: $(target-user-gui-rotation-selftest)

gui-rotation-selftest: $(O)/user/gui-rotation-selftest.elf
.PHONY: gui-rotation-selftest

target-user-gui-cutout-selftest += $(O)/user/gui/tests/cutout-selftest.c.o
target-user-gui-cutout-selftest += $(O)/user/gui/safe-area.c.o
$(O)/user/gui-cutout-selftest.elf: $(target-user-gui-cutout-selftest)

gui-cutout-selftest: $(O)/user/gui-cutout-selftest.elf
.PHONY: gui-cutout-selftest

target-user-gui-watch-ambient-selftest += $(O)/user/gui/tests/watch-ambient-selftest.c.o
target-user-gui-watch-ambient-selftest += $(O)/user/gui/watch-ambient.c.o
$(O)/user/gui-watch-ambient-selftest.elf: $(target-user-gui-watch-ambient-selftest)

gui-watch-ambient-selftest: $(O)/user/gui-watch-ambient-selftest.elf
.PHONY: gui-watch-ambient-selftest
target-user-gui-window-client-selftest += $(O)/user/gui/tests/window-client-selftest.c.o
target-user-gui-window-client-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-gui-window-client-selftest += $(O)/user/libgui.so
target-user-gui-window-client-selftest += $(O)/user/liblvgl.so
$(O)/user/gui-window-client-selftest.elf: $(target-user-gui-window-client-selftest)

gui-window-client-selftest: $(O)/user/gui-window-client-selftest.elf
.PHONY: gui-window-client-selftest

target-user-window-ime-target-selftest += \
	$(O)/user/gui/tests/window-ime-target.c.o
target-user-window-ime-target-selftest += $(O)/user/libgui.so
$(O)/user/window-ime-target-selftest.elf: $(target-user-window-ime-target-selftest)

window-ime-target-selftest: $(O)/user/window-ime-target-selftest.elf
.PHONY: window-ime-target-selftest

target-user-gui-anr-ui-selftest += $(O)/user/gui/tests/anr-ui-selftest.c.o
target-user-gui-anr-ui-selftest += $(O)/user/libgui.so
target-user-gui-anr-ui-selftest += $(O)/user/liblvgl.so
target-flags-user-gui-tests-anr-ui-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
$(O)/user/gui-anr-ui-selftest.elf: $(target-user-gui-anr-ui-selftest)

gui-anr-ui-selftest: $(O)/user/gui-anr-ui-selftest.elf
.PHONY: gui-anr-ui-selftest

# The host itself is linked in, so that it calls the test's stand-ins rather than libgui's own.
$(O)/user/gui-app-host-selftest.elf: $(O)/user/gui/tests/app-host-selftest.c.o \
	$(O)/user/gui/lvgl-app-host.c.o \
	$(O)/user/gui/tests/window-fake.c.o $(O)/user/libgui.so $(O)/user/liblvgl.so
target-flags-user-gui-tests-app-host-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

target-user-gui-window-configuration-selftest += \
	$(O)/user/gui/tests/window-configuration-selftest.c.o
target-user-gui-window-configuration-selftest += \
	$(O)/user/gui/form-factor.c.o \
	$(O)/user/gui/window-configuration.c.o
$(O)/user/gui-window-configuration-selftest.elf: \
	$(target-user-gui-window-configuration-selftest) \
	$(O)/user/libc.so

gui-window-configuration-selftest: $(O)/user/gui-window-configuration-selftest.elf
.PHONY: gui-window-configuration-selftest

target-user-gui-activity-selftest += $(O)/user/gui/tests/activity-selftest.c.o
target-user-gui-activity-selftest += $(O)/user/gui/activity.c.o

$(O)/user/gui-activity-selftest.elf: $(target-user-gui-activity-selftest)

gui-activity-selftest: $(O)/user/gui-activity-selftest.elf
.PHONY: gui-activity-selftest

target-user-gui-terminal-protocol-selftest += $(O)/user/gui/tests/terminal-protocol.c.o
target-user-gui-terminal-protocol-selftest += $(O)/user/libgui.so
target-user-gui-terminal-protocol-selftest += $(O)/user/liblvgl.so
$(O)/user/gui-terminal-protocol-selftest.elf: $(target-user-gui-terminal-protocol-selftest)

gui-terminal-protocol-selftest: $(O)/user/gui-terminal-protocol-selftest.elf
.PHONY: gui-terminal-protocol-selftest

target-user-gui-accessibility-selftest += $(O)/user/gui/tests/accessibility-selftest.c.o
$(O)/user/gui-accessibility-selftest.elf: \
	$(target-user-gui-accessibility-selftest) \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so

gui-accessibility-selftest: $(O)/user/gui-accessibility-selftest.elf
.PHONY: gui-accessibility-selftest

target-user-gui-i18n-selftest += $(O)/user/gui/tests/i18n-selftest.c.o
$(O)/user/gui-i18n-selftest.elf: \
	$(target-user-gui-i18n-selftest) \
	$(O)/user/libgui.so \
	$(O)/user/liblvgl.so

gui-i18n-selftest: $(O)/user/gui-i18n-selftest.elf
.PHONY: gui-i18n-selftest

target-user-gui-resource-qualifier-selftest += \
	$(O)/user/gui/tests/resource-qualifier-selftest.c.o
target-user-gui-resource-qualifier-selftest += $(O)/user/libgui.so
$(O)/user/gui-resource-qualifier-selftest.elf: \
	$(target-user-gui-resource-qualifier-selftest)

gui-resource-qualifier-selftest: $(O)/user/gui-resource-qualifier-selftest.elf
.PHONY: gui-resource-qualifier-selftest

target-flags-user-gui-tests-css-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/gui-css-selftest.elf: $(O)/user/gui/tests/css-selftest.c.o \
	$(O)/user/libgui.so $(O)/user/liblvgl.so

gui-css-selftest: $(O)/user/gui-css-selftest.elf
.PHONY: gui-css-selftest

target-flags-user-gui-tests-xml-script-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src

$(O)/user/gui-xml-selftest.elf: \
	$(O)/user/gui/tests/xml-script-selftest.c.o \
	$(O)/user/libguiscript.so $(O)/user/libscript.so \
	$(O)/user/libgui.so $(O)/user/liblvgl.so

gui-xml-selftest: $(O)/user/gui-xml-selftest.elf
.PHONY: gui-xml-selftest

target-flags-user-gui-tests-nav-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
$(O)/user/gui-nav-selftest.elf: \
	$(O)/user/gui/tests/nav-selftest.c.o \
	$(O)/user/gui/tests/window-fake.c.o \
	$(O)/user/libgui.so $(O)/user/liblvgl.so
gui-nav-selftest: $(O)/user/gui-nav-selftest.elf
.PHONY: gui-nav-selftest

target-flags-user-gui-tests-m3-widgets-selftest.c.o += \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src
$(O)/user/gui-m3-widgets-selftest.elf: \
	$(O)/user/gui/tests/m3-widgets-selftest.c.o \
	$(O)/user/gui/tests/window-fake.c.o \
	$(O)/user/libgui.so $(O)/user/liblvgl.so
gui-m3-widgets-selftest: $(O)/user/gui-m3-widgets-selftest.elf
.PHONY: gui-m3-widgets-selftest

$(O)/user/gui-pinch-selftest.elf: \
	$(O)/user/gui/tests/pinch-selftest.c.o \
	$(O)/user/libgui.so
gui-pinch-selftest: $(O)/user/gui-pinch-selftest.elf
.PHONY: gui-pinch-selftest

host-css-selftest := $(O)/user/gui/tests/css-host-selftest
gui-css-host-selftest: $(host-css-selftest)
	@cd $(O) && ./user/gui/tests/css-host-selftest
.PHONY: gui-css-host-selftest

$(host-css-selftest): \
	$(TOPDIR)/user/gui/tests/css-host-selftest.c \
	$(TOPDIR)/user/gui/css-parse.c \
	$(TOPDIR)/user/gui/theme-pack.c \
	$(TOPDIR)/user/libconf/flat.c \
	$(TOPDIR)/user/gui/tests/host/compat.h
	@mkdir -p $(dir $@)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -std=gnu23 -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		-D_XOPEN_SOURCE=700 -D_DEFAULT_SOURCE=1 \
		-include $(TOPDIR)/user/gui/tests/host/compat.h \
		-I$(TOPDIR)/user/gui/tests/host -I$(TOPDIR)/include -I$(TOPDIR) \
		$(filter %.c,$^) -o $@
