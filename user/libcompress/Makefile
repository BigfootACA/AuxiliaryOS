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
