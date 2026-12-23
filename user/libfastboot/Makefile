target-user-libfastboot := $(O)/user/libfastboot/image.c.o \
	$(O)/user/libfastboot/sparse.c.o \
	$(O)/user/libfastboot/bridge.c.o
target-flags-user-libfastboot += -Wl,-soname,libfastboot.so

$(O)/user/libfastboot/%.c.o: $(TOPDIR)/user/fastboot/%.c \
		$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@CMD="$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		-DUSER -fPIC -c $< -o $@"; \
	$${CMD} && echo "$<" "$@" "$${CMD}" >> $(O)/commands.lst

$(O)/user/libfastboot.so: $(target-user-libfastboot) \
		$(O)/user/libcompress.so $(O)/user/libc.so
target-user += $(O)/user/libfastboot.stripped.so
