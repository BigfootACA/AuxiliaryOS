image-kernel-core := $(O)/kernel/lib/image/core.c.o
image-kernel-codecs := $(O)/kernel/lib/image/png.c.o \
	$(O)/kernel/lib/image/jpeg.c.o
image-kernel-third-party := $(O)/kernel/lib/image/lodepng.c.o \
	$(O)/kernel/lib/image/tjpgd.c.o

target-flags-kernel-lib-image += -DIMAGE_KERNEL \
	-I$(TOPDIR)/libs/lvgl/src/libs/lodepng \
	-I$(TOPDIR)/libs/lvgl/src/libs/tjpgd
target-flags-kernel-lib-image-lodepng.c.o += \
	-DLODEPNG_NO_COMPILE_DISK -DLODEPNG_NO_COMPILE_ENCODER \
	-DLODEPNG_NO_COMPILE_ANCILLARY_CHUNKS \
	-DLODEPNG_MAX_ALLOC=33554432 -Wno-unused-function
target-flags-kernel-lib-image-tjpgd.c.o += -DLV_USE_TJPGD=1

$(O)/kernel/lib/image/lodepng.c.o: \
		$(TOPDIR)/libs/lvgl/src/libs/lodepng/lodepng.c \
		$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		-DIMAGE_KERNEL -DLODEPNG_NO_COMPILE_DISK \
		-DLODEPNG_NO_COMPILE_ENCODER -DLODEPNG_NO_COMPILE_ANCILLARY_CHUNKS \
		-DLODEPNG_MAX_ALLOC=33554432 -Wno-unused-function -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/image/tjpgd.c.o: \
		$(TOPDIR)/libs/lvgl/src/libs/tjpgd/tjpgd.c \
		$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		-DIMAGE_KERNEL -DLV_USE_TJPGD=1 -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/image/builtin.a: $(image-kernel-core) $(image-kernel-codecs) \
		$(image-kernel-third-party)
target-kernel-lib += $(O)/kernel/lib/image/builtin.a
