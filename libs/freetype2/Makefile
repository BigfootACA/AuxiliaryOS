# FreeType 2.14.1, reduced to the modules required for TrueType bitmap fonts.

freetype2-src-root := $(TOPDIR)/libs/freetype2/upstream/src

freetype2-sources := \
	$(freetype2-src-root)/base/ftbase.c \
	$(freetype2-src-root)/base/ftbitmap.c \
	$(freetype2-src-root)/base/ftdebug.c \
	$(freetype2-src-root)/base/ftglyph.c \
	$(freetype2-src-root)/base/ftinit.c \
	$(freetype2-src-root)/base/ftmm.c \
	$(freetype2-src-root)/sfnt/sfnt.c \
	$(freetype2-src-root)/smooth/smooth.c \
	$(freetype2-src-root)/truetype/truetype.c

target-libs-freetype2 := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(freetype2-sources))

target-flags-libs-freetype2 += \
	-fPIC \
	-DUSER \
	-DFT2_BUILD_LIBRARY \
	-DFT_CONFIG_OPTIONS_H=\"lvgl/src/libs/freetype/ftoption.h\" \
	-DFT_CONFIG_MODULES_H=\"lvgl/src/libs/freetype/ftmodule.h\" \
	-I$(TOPDIR)/libs/freetype2/upstream/include \
	-I$(TOPDIR)/libs/freetype2/upstream/src \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-Wno-cast-function-type \
	-Wno-implicit-fallthrough \
	$(call gcc-only,-Wno-maybe-uninitialized) \
	-Wno-missing-field-initializers \
	-Wno-old-style-definition \
	-Wno-sign-compare \
	-Wno-unused-function \
	-Wno-unused-parameter \
	-Wno-unused-variable

target-flags-libs-freetype2-upstream-src-smooth-smooth.c.o += -fno-lto $(call stack-limit,32768)

ifeq ($(ARCH),arm64)
# Only liblvgl.so links FreeType: user code on normal memory, as for LVGL.
target-flags-libs-freetype2 += -mno-strict-align
endif

$(O)/libs/freetype2/builtin.a: $(target-libs-freetype2)
