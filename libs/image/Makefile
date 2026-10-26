target-libs-image += $(O)/libs/image/decode.c.o
target-libs-image += $(O)/libs/image/backend.c.o
target-libs-image += $(O)/libs/image/lodepng.c.o
target-libs-image += $(O)/libs/image/tjpgd.c.o
target-flags-libs-image += -fPIC -I$(TOPDIR)/libs/webp/upstream/src

image-png-flags := -DLODEPNG_NO_COMPILE_DISK -DLODEPNG_NO_COMPILE_ENCODER -DLODEPNG_NO_COMPILE_ANCILLARY_CHUNKS \
	-DLODEPNG_MAX_ALLOC=33554432
target-flags-libs-image-decode.c.o += $(image-png-flags)

$(O)/libs/image/lodepng.c.o: $(TOPDIR)/libs/lvgl/src/libs/lodepng/lodepng.c $(O)/include/config.h $(O)/.build-options
	@mkdir -p $(@D)
	$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -fPIC $(image-png-flags) -Wno-unused-function -c $< -o $@

$(O)/libs/image/tjpgd.c.o: $(TOPDIR)/libs/lvgl/src/libs/tjpgd/tjpgd.c $(O)/include/config.h $(O)/.build-options
	@mkdir -p $(@D)
	$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -fPIC -DLV_USE_TJPGD=1 -c $< -o $@

$(O)/libs/image/builtin.a: $(target-libs-image)
target-libs += $(O)/libs/image/builtin.a

target-user-image-selftest += $(O)/libs/image/tests/selftest.c.o
target-user-image-selftest += $(O)/libs/image/builtin.a
target-user-image-selftest += $(O)/libs/image/webp.c.o
target-user-image-selftest += $(O)/libs/webp/builtin.a

$(O)/user/image-selftest.elf: $(target-user-image-selftest)
target-user += $(O)/user/image-selftest.stripped.elf

image-selftest: $(O)/user/image-selftest.elf
.PHONY: image-selftest
