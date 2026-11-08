include $(TOPDIR)/kernel/lib/compress/sources.mk

compress-kernel-objs := $(addprefix $(O)/kernel/lib/compress/,$(patsubst %.c,%.c.o,$(compress-format-src)))

ifdef compress-need-zlib
compress-kernel-objs += $(O)/kernel/lib/compress/zlib/glue.c.o
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/zlib/,$(patsubst %.c,%.c.o,$(compress-zlib-kernel-src)))
endif

ifdef compress-need-lzma
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/lzma/adapter/,$(patsubst %.c,%.c.o,$(compress-lzma-adapter-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/lzma/,$(patsubst %.c,%.c.o,$(compress-lzma-src)))
endif

ifdef compress-need-bzip2
compress-kernel-objs += $(O)/kernel/lib/compress/bzip2/adapter/glue.c.o
compress-kernel-objs += $(O)/kernel/lib/compress/bzip2/decode.c.o
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/bzip2/,$(patsubst %.c,%.c.o,$(compress-bzip2-kernel-src)))
endif

ifdef compress-need-lz4
compress-kernel-objs += $(O)/kernel/lib/compress/lz4/compress.c.o
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/lz4/lib/,$(patsubst %.c,%.c.o,$(compress-lz4-src)))
endif

ifdef compress-need-zstd
compress-kernel-objs += $(O)/kernel/lib/compress/zstd/compress.c.o
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/zstd/common/,$(patsubst %.c,%.c.o,$(compress-zstd-common-src)))
compress-kernel-objs += $(addprefix $(O)/kernel/lib/compress/zstd/decompress/,$(patsubst %.c,%.c.o,$(compress-zstd-decompress-src)))
endif

$(O)/kernel/lib/compress/%.c.o: $(TOPDIR)/kernel/lib/compress/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/zlib/glue.c.o: $(TOPDIR)/libs/zlib/glue.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DZ_PREFIX -DZ_SOLO -I$(TOPDIR)/libs/zlib/upstream \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/zlib/upstream/%.c.o: $(TOPDIR)/libs/zlib/upstream/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DZ_PREFIX -DZ_SOLO -w -I$(TOPDIR)/libs/zlib/upstream \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/lzma/adapter/%.c.o: $(TOPDIR)/libs/lzma/%.c $(O)/include/config.h $(build-options-stamp)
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

$(O)/kernel/lib/compress/bzip2/adapter/glue.c.o: $(TOPDIR)/libs/bzip2/glue.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DBZ_NO_STDIO -I$(TOPDIR)/libs/bzip2/upstream -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/bzip2/decode.c.o: $(TOPDIR)/libs/bzip2/decode.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DBZ_NO_STDIO -Wno-unused-parameter -Wno-unused-but-set-variable \
		-Wno-implicit-fallthrough $(stack-unlimited) \
		-I$(TOPDIR)/libs/bzip2/upstream \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/bzip2/%.c.o: $(TOPDIR)/libs/bzip2/upstream/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DBZ_NO_STDIO -w $(stack-unlimited) -I$(TOPDIR)/libs/bzip2/upstream \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/lz4/compress.c.o: $(TOPDIR)/libs/lz4/compress.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-I$(TOPDIR)/libs/lz4/upstream/lib -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/lz4/lib/%.c.o: $(TOPDIR)/libs/lz4/upstream/lib/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-std=gnu11 -include stdint.h -DLZ4_HEAPMODE=1 -DLZ4F_HEAPMODE=1 -w $(stack-unlimited) \
		-I$(TOPDIR)/libs/lz4/upstream/lib -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/zstd/compress.c.o: $(TOPDIR)/libs/zstd/compress.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-I$(TOPDIR)/libs/zstd/upstream/lib -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/zstd/common/%.c.o: $(TOPDIR)/libs/zstd/upstream/lib/common/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DZSTD_NO_INTRINSICS -DZSTD_DISABLE_ASM -DZSTD_TRACE=0 -include stdint.h -w $(stack-unlimited) \
		-I$(TOPDIR)/libs/zstd/upstream/lib \
		-I$(TOPDIR)/libs/zstd/upstream/lib/common \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/zstd/decompress/%.c.o: $(TOPDIR)/libs/zstd/upstream/lib/decompress/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DKERNEL \
		-DZSTD_NO_INTRINSICS -DZSTD_DISABLE_ASM -DZSTD_TRACE=0 -include stdint.h -w $(stack-unlimited) \
		-I$(TOPDIR)/libs/zstd/upstream/lib \
		-I$(TOPDIR)/libs/zstd/upstream/lib/common \
		-I$(TOPDIR)/libs/zstd/upstream/lib/decompress -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/kernel/lib/compress/builtin.a: $(compress-kernel-objs)
target-kernel-lib += $(O)/kernel/lib/compress/builtin.a
