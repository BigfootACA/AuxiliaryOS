# LVGL 9.2.2 shared library for AuxiliaryOS userspace.

lvgl-src-root := $(TOPDIR)/libs/lvgl/src

lvgl-sources := $(shell find $(lvgl-src-root) -name '*.c' \
	! -path '$(lvgl-src-root)/drivers/*' \
	! -path '$(lvgl-src-root)/libs/*' \
	! -name 'lv_freertos.c' \
	! -name 'lv_rtthread.c' \
	! -name 'lv_windows.c' \
	! -name 'lv_cmsis_rtos2.c' \
	! -name 'lv_mqx.c' \
	| sort) \
	$(wildcard $(lvgl-src-root)/libs/bin_decoder/*.c) \
	$(wildcard $(lvgl-src-root)/libs/freetype/*.c) \
	$(wildcard $(lvgl-src-root)/libs/fsdrv/lv_fs_memfs.c) \
	$(wildcard $(lvgl-src-root)/libs/lodepng/*.c) \
	$(wildcard $(lvgl-src-root)/libs/tjpgd/*.c)

target-libs-lvgl := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(lvgl-sources))
target-libs-lvgl += $(O)/user/gui/fonts/liberation_sans_lat_ttf.S.o
$(O)/user/gui/fonts/liberation_sans_lat_ttf.S.o: \
	$(TOPDIR)/user/gui/fonts/liberation_sans_lat.ttf
target-libs-lvgl += $(O)/user/gui/fonts/freetype_fallback_fonts.S.o
target-libs-lvgl += $(target-libs-freetype2)

$(O)/user/gui/fonts/freetype_fallback_fonts.S.o: \
	$(TOPDIR)/user/gui/fonts/aux_cjk_ui.ttf \
	$(TOPDIR)/user/gui/fonts/aux_lvgl_icons.ttf

target-flags-libs-lvgl += \
	-fPIC \
	-DUSER \
	-DLV_CONF_INCLUDE_SIMPLE \
	-DLV_LVGL_H_INCLUDE_SIMPLE \
	-I$(TOPDIR)/libs/freetype2/upstream/include \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-Wno-unused-parameter \
	-Wno-unused-function \
	-Wno-unused-variable \
	-Wno-missing-field-initializers \
	-Wno-cast-function-type \
	-Wno-empty-body \
	-Wno-char-subscripts \
	-Wno-sign-compare \
	$(call gcc-only,-Wno-maybe-uninitialized) \
	$(call gcc-only,-Wno-stringop-overflow) \
	-Wno-strict-aliasing

target-flags-libs-lvgl-src-libs-tjpgd-tjpgd.c.o += -DLV_USE_TJPGD=1
target-flags-libs-lvgl-src-widgets-buttonmatrix-lv_buttonmatrix.c.o += -Wno-unused-but-set-variable

ifeq ($(ARCH),arm64)
# LVGL is user code on normal memory, where unaligned loads are fine; the
# kernel's -mstrict-align turned its pixel and glyph code into byte accesses.
target-flags-libs-lvgl += -mno-strict-align
endif

$(O)/libs/lvgl/builtin.a: $(target-libs-lvgl)

target-flags-user-liblvgl.so += \
	-Wl,-soname,liblvgl.so \
	-Wl,--hash-style=sysv

$(O)/user/liblvgl.so: $(target-libs-lvgl) $(O)/user/libc.so
target-user += $(O)/user/liblvgl.stripped.so
target-user-lvgl := $(O)/user/liblvgl.so
