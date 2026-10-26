# NanoSVG 1.0, the SVG parser and rasteriser behind the icon theme.

target-libs-nanosvg += $(O)/libs/nanosvg/nanosvg.c.o

target-flags-libs-nanosvg += \
	-fPIC \
	-DUSER \
	-I$(TOPDIR)/libs/nanosvg/upstream/src \
	-Wno-sign-compare \
	-Wno-unused-parameter \
	-Wno-unused-but-set-variable \
	-Wno-float-conversion \
	-Wno-conversion \
	-Wno-double-promotion \
	-Wno-missing-field-initializers \
	-Wno-shadow \
	-Wno-strict-overflow

$(O)/libs/nanosvg/builtin.a: $(target-libs-nanosvg)
