libzip-source-dir := libs/libzip/upstream/lib
libzip-upstream-dir := $(TOPDIR)/$(libzip-source-dir)
ifeq ($(ARCH),x86_64)
target-flags-libs-libzip += -Wno-error=frame-larger-than=
endif
libzip-exclude := \
	zip_algorithm_bzip2.c zip_algorithm_deflate.c zip_algorithm_xz.c zip_algorithm_zstd.c \
	zip_crypto_commoncrypto.c zip_crypto_gnutls.c zip_crypto_mbedtls.c zip_crypto_openssl.c zip_crypto_win.c \
	zip_fdopen.c zip_random_unix.c zip_random_uwp.c zip_random_win32.c \
	zip_source_file_common.c zip_source_file_stdio.c zip_source_file_stdio_named.c \
	zip_source_file_win32.c zip_source_file_win32_ansi.c zip_source_file_win32_named.c \
	zip_source_file_win32_utf16.c zip_source_file_win32_utf8.c \
	zip_source_pkware_encode.c zip_source_winzip_aes_decode.c \
	zip_source_winzip_aes_encode.c zip_winzip_aes.c
libzip-sources := $(filter-out $(addprefix $(libzip-source-dir)/,$(libzip-exclude)),\
	$(wildcard $(libzip-source-dir)/*.c))
target-libs-libzip := $(addprefix $(O)/,$(patsubst %.c,%.c.o,$(libzip-sources)))
target-libs-libzip += $(O)/libs/libzip/zipfs-adapter.c.o
target-libs-libzip += $(O)/libs/libzip/zipfs-check.c.o
target-libs-libzip += $(O)/libs/libzip/zipfs-name.c.o
target-libs-libzip += $(O)/libs/libzip/zipfs-time.c.o
target-libs-libzip += $(O)/libs/libzip/zip_err_str.c.o
target-flags-libs-libzip += -fPIC -iquote $(TOPDIR)/libs/libzip \
	-I$(TOPDIR)/libs/libzip -I$(TOPDIR)/libs/libzip/include -I$(libzip-upstream-dir) \
	-I$(TOPDIR)/libs/zlib/kernel/include \
	-include $(TOPDIR)/libs/libzip/zipfs-kernel.h -Wno-unused-parameter \
	-fno-lto $(stack-unlimited) $(call gcc-only,-Wno-error=maybe-uninitialized)
# Nonseekable sources use an 8 KiB skip buffer; URL sources are seekable.
target-flags-libs-libzip-upstream-lib-zip_source_window.c.o += -fno-lto $(stack-warning-only)
target-flags-libs-libzip-upstream-lib-zip_close.c.o += -fno-lto $(stack-warning-only)

$(O)/libs/libzip/zip_err_str.c: $(TOPDIR)/libs/libzip/upstream/cmake/GenerateZipErrorStrings.cmake \
	$(libzip-upstream-dir)/zip.h $(libzip-upstream-dir)/zipint.h
	$(guard-output)
	@mkdir -p $(@D)
	@cd $(@D)&&cmake "-DPROJECT_SOURCE_DIR=$(TOPDIR)/libs/libzip/upstream" \
		-P $(TOPDIR)/libs/libzip/upstream/cmake/GenerateZipErrorStrings.cmake

.SECONDARY: $(O)/libs/libzip/zip_err_str.c

$(O)/libs/libzip/zip_err_str.c.o: $(O)/libs/libzip/zip_err_str.c
	$(guard-output)
	@echo "  CC      $$(realpath --relative-to=$(O) $@)"
	@$(CC) -MMD $(default-incs) $(default-ccflags) $(default-cflags) \
		$(target-flags-libs-libzip) -include $(TOPDIR)/libs/libzip/zip-err-str.h \
		-Wno-error -c $< -o $@

$(O)/libs/libzip/builtin.a: $(target-libs-libzip)
target-libs += $(O)/libs/libzip/builtin.a
