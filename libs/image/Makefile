image-framework := $(O)/libs/image/framework.a
image-legacy := $(O)/libs/image/legacy.a
image-user-codecs := $(O)/libs/image/jpeg.c.o $(O)/libs/image/png.c.o \
	$(O)/libs/image/gif.c.o $(O)/libs/image/qoi.c.o $(O)/libs/image/webp.c.o
image-user-libs := $(O)/libs/jpeg-turbo/builtin.a $(O)/libs/libpng/builtin.a \
	$(O)/libs/giflib/builtin.a $(O)/libs/zlib/builtin.a \
	$(O)/libs/qoi/builtin.a $(O)/libs/webp/builtin.a

target-flags-libs-image += -fPIC
target-flags-libs-image-jpeg.c.o += -I$(TOPDIR)/libs/jpeg-turbo/config \
	-I$(TOPDIR)/libs/jpeg-turbo/upstream/src
target-flags-libs-image-png.c.o += -I$(TOPDIR)/libs/libpng/config \
	-I$(TOPDIR)/libs/libpng/upstream
target-flags-libs-image-gif.c.o += -I$(TOPDIR)/libs/giflib/upstream
target-flags-libs-image-qoi.c.o += -I$(TOPDIR)/libs/qoi/upstream
target-flags-libs-image-webp.c.o += -I$(TOPDIR)/libs/webp/upstream/src

image-png-flags := -DLODEPNG_NO_COMPILE_DISK -DLODEPNG_NO_COMPILE_ENCODER -DLODEPNG_NO_COMPILE_ANCILLARY_CHUNKS \
	-DLODEPNG_MAX_ALLOC=33554432
target-flags-libs-image-decode.c.o += $(image-png-flags)

$(O)/libs/image/lodepng.c.o: $(TOPDIR)/libs/lvgl/src/libs/lodepng/lodepng.c $(O)/include/config.h $(O)/.build-options
	@mkdir -p $(@D)
	$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -fPIC $(image-png-flags) -Wno-unused-function -c $< -o $@

$(image-framework): $(O)/libs/image/backend.c.o
$(image-legacy): $(O)/libs/image/backend.c.o $(O)/libs/image/decode.c.o $(O)/libs/image/lodepng.c.o
target-libs += $(image-legacy)

target-user-image-selftest += $(O)/libs/image/tests/selftest.c.o
target-user-image-selftest += $(image-framework) $(image-user-codecs)
target-user-image-selftest += $(image-user-libs)
target-flags-libs-image-tests-selftest.c.o += -DUSER
target-flags-user-image-selftest.elf += -Wl,--gc-sections \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free

$(O)/user/image-selftest.elf: $(target-user-image-selftest)
target-user += $(O)/user/image-selftest.stripped.elf

image-selftest: $(O)/user/image-selftest.elf
.PHONY: image-selftest
