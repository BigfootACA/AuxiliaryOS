# Shared compressor core, built once for the kernel and once for userspace.
compress-core-src := core.c zlib.c
compress-zlib-kernel-src := inflate.c inffast.c inftrees.c
compress-zlib-user-src := upstream/adler32.c upstream/crc32.c \
	upstream/deflate.c upstream/inflate.c upstream/inffast.c \
	upstream/inftrees.c upstream/trees.c upstream/zutil.c
compress-kernel-objs := $(addprefix $(O)/kernel/lib/compress/,$(patsubst %.c,%.c.o,$(compress-core-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/zlib/,$(patsubst %.c,%.c.o,$(compress-zlib-kernel-src)))

$(O)/kernel/lib/compress/%.c.o: $(TOPDIR)/libs/compress/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-I$(TOPDIR)/libs/zlib/kernel/include -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/zlib/%.c.o: $(TOPDIR)/libs/zlib/kernel/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-I$(TOPDIR)/libs/zlib/kernel/include -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/builtin.a: $(compress-kernel-objs)
target-kernel-lib += $(O)/kernel/lib/compress/builtin.a
target-user-libcompress += $(addprefix $(O)/user/libcompress/,$(patsubst %.c,%.c.o,$(compress-core-src)))
target-user-libcompress += $(addprefix $(O)/user/libcompress/zlib/,$(patsubst %.c,%.c.o,$(notdir $(compress-zlib-user-src))))

$(O)/user/libcompress/%.c.o: $(TOPDIR)/libs/compress/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DUSER -fPIC -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/libcompress/zlib/%.c.o: $(TOPDIR)/libs/zlib/upstream/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DUSER -DZ_PREFIX -DZ_SOLO -fPIC -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/libcompress.so: $(target-user-libcompress) $(O)/user/libc.so
target-flags-user-libcompress.so += -Wl,-soname,libcompress.so
target-user += $(O)/user/libcompress.stripped.so
target-user-compress-test += $(O)/user/compress-test/main.c.o
target-user-compress-test += $(O)/user/libcompress.so
$(O)/user/compress-test.elf: $(target-user-compress-test)
target-user += $(O)/user/compress-test.stripped.elf
