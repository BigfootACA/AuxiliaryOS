# Shared compressor core, built once for the kernel and once for userspace.
compress-core-src := core.c zlib.c
compress-lzma-adapter-src := xz.c lzma.c shim.c crc.c
compress-lzma-src := Alloc.c Bcj2.c Bra.c Bra86.c Delta.c Lzma2Dec.c LzmaDec.c \
	Sha256.c Xz.c XzCrc64.c XzCrc64Opt.c XzDec.c
ifeq ($(ARCH),x86_64)
compress-lzma-src += CpuArch.c
endif
compress-bzip2-adapter-src := bzip2.c
compress-bzip2-kernel-local-src := decode.c
compress-bzip2-kernel-src := crctable.c decompress.c randtable.c
compress-bzip2-user-src := blocksort.c bzlib.c compress.c crctable.c decompress.c \
	huffman.c randtable.c
compress-zlib-kernel-src := inflate.c inffast.c inftrees.c
compress-zlib-user-src := upstream/adler32.c upstream/crc32.c \
	upstream/deflate.c upstream/inflate.c upstream/inffast.c \
	upstream/inftrees.c upstream/trees.c upstream/zutil.c
compress-kernel-objs := $(addprefix $(O)/kernel/lib/compress/,$(patsubst %.c,%.c.o,$(compress-core-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/zlib/,$(patsubst %.c,%.c.o,$(compress-zlib-kernel-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/lzma-adapter/,$(patsubst %.c,%.c.o,$(compress-lzma-adapter-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/lzma/,$(patsubst %.c,%.c.o,$(compress-lzma-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/bzip2-adapter/,$(patsubst %.c,%.c.o,$(compress-bzip2-adapter-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/bzip2-decode/,$(patsubst %.c,%.c.o,$(compress-bzip2-kernel-local-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/bzip2/,$(patsubst %.c,%.c.o,$(compress-bzip2-kernel-src)))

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

$(O)/kernel/lib/compress/lzma-adapter/%.c.o: $(TOPDIR)/libs/lzma/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DZ7_ST -include stdint.h -U__ARM_FEATURE_CRC32 \
		-I$(TOPDIR)/libs/lzma/upstream/C -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/lzma/%.c.o: $(TOPDIR)/libs/lzma/upstream/C/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DZ7_ST -include stdint.h -U__ARM_FEATURE_CRC32 \
		-U__ARM_FEATURE_SHA2 -U__ARM_FEATURE_CRYPTO \
		-Wno-unused-parameter -Wno-unused-function -I$(TOPDIR)/libs/lzma/upstream/C \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/bzip2-adapter/%.c.o: $(TOPDIR)/libs/bzip2/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DBZ_NO_STDIO -I$(TOPDIR)/libs/bzip2/upstream -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/bzip2-decode/%.c.o: $(TOPDIR)/libs/bzip2/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DBZ_NO_STDIO -Wno-unused-parameter -Wno-unused-but-set-variable \
		-Wno-implicit-fallthrough -fno-lto -I$(TOPDIR)/libs/bzip2/upstream \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/bzip2/%.c.o: $(TOPDIR)/libs/bzip2/upstream/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DBZ_NO_STDIO -Wno-unused-parameter -Wno-unused-but-set-variable \
		-Wno-implicit-fallthrough -fno-lto -I$(TOPDIR)/libs/bzip2/upstream \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/builtin.a: $(compress-kernel-objs)
target-kernel-lib += $(O)/kernel/lib/compress/builtin.a
