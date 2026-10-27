target-user-libcompress += $(addprefix $(O)/user/libcompress/,$(patsubst %.c,%.c.o,$(compress-core-src)))
target-user-libcompress += $(addprefix $(O)/user/libcompress/zlib/,$(patsubst %.c,%.c.o,$(notdir $(compress-zlib-user-src))))
target-user-libcompress += $(addprefix $(O)/user/libcompress/lzma-adapter/,$(patsubst %.c,%.c.o,$(compress-lzma-adapter-src)))
target-user-libcompress += $(addprefix $(O)/user/libcompress/lzma/,$(patsubst %.c,%.c.o,$(compress-lzma-src)))
target-user-libcompress += $(addprefix $(O)/user/libcompress/bzip2-adapter/,$(patsubst %.c,%.c.o,$(compress-bzip2-adapter-src)))
target-user-libcompress += $(addprefix $(O)/user/libcompress/bzip2/,$(patsubst %.c,%.c.o,$(compress-bzip2-user-src)))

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

$(O)/user/libcompress/lzma-adapter/%.c.o: $(TOPDIR)/libs/lzma/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DUSER -fPIC \
		-DZ7_ST -include stdint.h -U__ARM_FEATURE_CRC32 \
		-I$(TOPDIR)/libs/lzma/upstream/C -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/libcompress/lzma/%.c.o: $(TOPDIR)/libs/lzma/upstream/C/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DUSER -fPIC \
		-DZ7_ST -include stdint.h -U__ARM_FEATURE_CRC32 \
		-U__ARM_FEATURE_SHA2 -U__ARM_FEATURE_CRYPTO \
		-Wno-unused-parameter -Wno-unused-function -I$(TOPDIR)/libs/lzma/upstream/C \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/libcompress/bzip2-adapter/%.c.o: $(TOPDIR)/libs/bzip2/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DUSER -fPIC \
		-DBZ_NO_STDIO -I$(TOPDIR)/libs/bzip2/upstream -c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/libcompress/bzip2/%.c.o: $(TOPDIR)/libs/bzip2/upstream/%.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) -DUSER -fPIC \
		-DBZ_NO_STDIO -Wno-unused-parameter -Wno-unused-but-set-variable \
		-Wno-implicit-fallthrough -Wno-error=stack-usage=4096 -fno-lto \
		-I$(TOPDIR)/libs/bzip2/upstream \
		-c $< -o $@";\
	$${CMD}&&echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/libcompress.so: $(target-user-libcompress) $(O)/user/libc.so
target-flags-user-libcompress.so += -Wl,-soname,libcompress.so
target-user += $(O)/user/libcompress.stripped.so
