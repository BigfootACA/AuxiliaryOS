libpng-sources := png.c pngerror.c pngget.c pngmem.c pngpread.c pngread.c \
	pngrio.c pngrtran.c pngrutil.c pngset.c pngtrans.c
libpng-objects := $(addprefix $(O)/libs/libpng/upstream/,$(patsubst %.c,%.c.o,$(libpng-sources)))

target-flags-libs-libpng += -fPIC -fno-lto -DPNG_NO_STDIO -DZ_PREFIX \
	-DPNG_ARM_NEON_OPT=0 \
	-I$(TOPDIR)/libs/libpng/config -I$(TOPDIR)/libs/libpng/upstream \
	-I$(TOPDIR)/libs/zlib/upstream -Wno-unused-parameter -Wno-sign-compare \
	-Wno-missing-field-initializers $(stack-unlimited)

$(O)/libs/libpng/builtin.a: $(libpng-objects)
