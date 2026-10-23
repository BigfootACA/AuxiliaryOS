# FreeType 2.14.1, reduced to the modules required for TrueType bitmap fonts.

freetype2-src-root := $(TOPDIR)/libs/freetype2/src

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
	-I$(TOPDIR)/libs/freetype2/include \
	-I$(TOPDIR)/libs/freetype2/src \
	-I$(TOPDIR)/libs/lvgl \
	-I$(TOPDIR)/libs/lvgl/src \
	-Wno-cast-function-type \
	-Wno-implicit-fallthrough \
	-Wno-maybe-uninitialized \
	-Wno-missing-field-initializers \
	-Wno-old-style-definition \
	-Wno-sign-compare \
	-Wno-unused-function \
	-Wno-unused-parameter \
	-Wno-unused-variable

target-flags-libs-freetype2-src-smooth-smooth.c.o += -fno-lto -Werror=stack-usage=32768

ifeq ($(ARCH),arm64)
# Only liblvgl.so links FreeType: user code on normal memory, as for LVGL.
target-flags-libs-freetype2 += -mno-strict-align
endif

$(O)/libs/freetype2/builtin.a: $(target-libs-freetype2)
