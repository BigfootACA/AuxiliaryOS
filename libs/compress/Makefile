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
