image-user-objects := $(addprefix $(O)/user/libimage/,\
	core.c.o png.c.o jpeg.c.o gif.c.o qoi.c.o webp.c.o)
image-user-libs := $(O)/libs/libpng/builtin.a $(O)/libs/jpeg-turbo/builtin.a \
	$(O)/libs/giflib/builtin.a $(O)/libs/qoi/builtin.a \
	$(O)/libs/webp/builtin.a $(O)/libs/zlib/builtin.a

target-flags-user-libimage += -DUSER -fPIC -I$(TOPDIR)/kernel/lib/image
target-flags-user-libimage-png.c.o += -I$(TOPDIR)/libs/libpng/config \
	-I$(TOPDIR)/libs/libpng/upstream
target-flags-user-libimage-jpeg.c.o += -I$(TOPDIR)/libs/jpeg-turbo/config \
	-I$(TOPDIR)/libs/jpeg-turbo/upstream/src
target-flags-user-libimage-gif.c.o += -I$(TOPDIR)/libs/giflib/upstream
target-flags-user-libimage-qoi.c.o += -I$(TOPDIR)/libs/qoi/upstream
target-flags-user-libimage-webp.c.o += -I$(TOPDIR)/libs/webp/upstream/src

$(O)/user/libimage/%.c.o: $(TOPDIR)/kernel/lib/image/%.c \
		$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@[ -x $(O)/utils/print-folder ]
	@DST=$$(realpath --relative-to=$(O) $@);\
	echo "  CC      $${DST}";\
	FLAGS="$(foreach var,$(shell $(O)/utils/print-folder $@),$(target-flags-$(var)))";\
	CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		$${FLAGS} -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

target-flags-user-libimage.so += -Wl,-soname,libimage.so \
	-Wl,--hash-style=sysv
$(O)/user/libimage.so: $(image-user-objects) $(image-user-libs) $(O)/user/libc.so
target-user += $(O)/user/libimage.stripped.so

target-user-image-selftest += $(O)/kernel/lib/image/tests/selftest.c.o
target-user-image-selftest += $(image-user-objects) $(image-user-libs)
target-user-image-selftest += $(O)/kernel/lib/image/tests/fixtures.S.o
target-user-image-selftest += $(O)/utils/efi-fixtures/image-codec-data.S.o
$(O)/kernel/lib/image/tests/fixtures.S.o: \
	$(TOPDIR)/kernel/lib/image/tests/fixtures/progressive.jpg \
	$(TOPDIR)/kernel/lib/image/tests/fixtures/palette.png \
	$(TOPDIR)/kernel/lib/image/tests/fixtures/animated.gif \
	$(TOPDIR)/kernel/lib/image/tests/fixtures/rgba.qoi \
	$(TOPDIR)/kernel/lib/image/tests/fixtures/still.webp \
	$(TOPDIR)/kernel/lib/image/tests/fixtures/animated.webp
target-flags-kernel-lib-image-tests-selftest.c.o += \
	-DUSER -fPIC -fno-stack-protector -I$(TOPDIR)/kernel/lib/image -I$(TOPDIR)/utils
target-flags-user-image-selftest.elf += -Wl,--gc-sections \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free

$(O)/user/image-selftest.elf: $(target-user-image-selftest)
target-user += $(O)/user/image-selftest.stripped.elf

image-selftest: $(O)/user/image-selftest.elf
.PHONY: image-selftest
