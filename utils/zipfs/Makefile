zipfs-host-flags := -std=gnu11 -O2 -g -Wall -Wextra -Werror -I$(TOPDIR)/libs/libzip
zipfs-host-libzip-flags := $(zipfs-host-flags) -Wno-error -Wno-unused-parameter \
	-Wno-unused-variable -Wno-stringop-truncation
zipfs-host-libzip-dir := $(TOPDIR)/libs/libzip/upstream/lib
zipfs-host-exclude := \
	zip_algorithm_bzip2.c zip_algorithm_xz.c zip_algorithm_zstd.c \
	zip_crypto_commoncrypto.c zip_crypto_gnutls.c zip_crypto_mbedtls.c \
	zip_crypto_openssl.c zip_crypto_win.c zip_random_uwp.c zip_random_win32.c \
	zip_source_file_win32.c zip_source_file_win32_ansi.c zip_source_file_win32_named.c \
	zip_source_file_win32_utf16.c zip_source_file_win32_utf8.c \
	zip_source_winzip_aes_decode.c zip_source_winzip_aes_encode.c zip_winzip_aes.c
zipfs-host-libzip-sources := $(filter-out $(addprefix $(zipfs-host-libzip-dir)/,$(zipfs-host-exclude)),\
	$(wildcard $(zipfs-host-libzip-dir)/*.c))
zipfs-host-libzip-objects := $(patsubst $(TOPDIR)/%.c,$(O)/utils/zipfs/host-%.c.o,$(zipfs-host-libzip-sources))
zipfs-host-libzip-objects += $(O)/utils/zipfs/zip_err_str.c.o
zipfs-host-libzip-objects += $(O)/utils/zipfs/host-libs-libzip-zipfs-check.c.o
zipfs-host-libzip-objects += $(O)/utils/zipfs/host-libs-libzip-zipfs-name.c.o
zipfs-host-libzip-objects += $(O)/utils/zipfs/host-libs-libzip-zipfs-time.c.o

$(O)/utils/zipfs/zip_err_str.c: $(TOPDIR)/libs/libzip/upstream/cmake/GenerateZipErrorStrings.cmake \
	$(zipfs-host-libzip-dir)/zip.h $(zipfs-host-libzip-dir)/zipint.h
	$(guard-output)
	@mkdir -p $(@D)
	@cd $(@D)&&cmake "-DPROJECT_SOURCE_DIR=$(TOPDIR)/libs/libzip/upstream" \
		-P $(TOPDIR)/libs/libzip/upstream/cmake/GenerateZipErrorStrings.cmake

$(O)/utils/zipfs/zip_err_str.c.o: $(O)/utils/zipfs/zip_err_str.c
	@mkdir -p $(@D)
	@$(HOSTCC) $(zipfs-host-libzip-flags) -iquote $(TOPDIR)/libs/libzip \
		-I$(zipfs-host-libzip-dir) -c $< -o $@

$(O)/utils/zipfs/host-%.c.o: $(TOPDIR)/%.c
	@mkdir -p $(@D)
	@$(HOSTCC) $(zipfs-host-libzip-flags) -iquote $(TOPDIR)/libs/libzip \
		-I$(zipfs-host-libzip-dir) -c $< -o $@

$(O)/utils/zipfs/host-libs-libzip-zipfs-check.c.o: $(TOPDIR)/libs/libzip/zipfs-check.c \
	$(TOPDIR)/libs/libzip/zipfs-check.h $(TOPDIR)/libs/libzip/zipfs-limits.h
	@mkdir -p $(@D)
	@$(HOSTCC) $(zipfs-host-flags) -c $< -o $@

$(O)/utils/zipfs/host-libs-libzip-zipfs-name.c.o: $(TOPDIR)/libs/libzip/zipfs-name.c \
	$(TOPDIR)/libs/libzip/zipfs-name.h
	@mkdir -p $(@D)
	@$(HOSTCC) $(zipfs-host-flags) -c $< -o $@

$(O)/utils/zipfs/host-libs-libzip-zipfs-time.c.o: $(TOPDIR)/libs/libzip/zipfs-time.c \
	$(TOPDIR)/libs/libzip/zipfs-time.h
	@mkdir -p $(@D)
	@$(HOSTCC) $(zipfs-host-flags) -c $< -o $@

$(O)/utils/zipfs/zipfs-selftest.c.o: $(TOPDIR)/utils/zipfs/zipfs-selftest.c
	@mkdir -p $(@D)
	@$(HOSTCC) $(zipfs-host-flags) -I$(zipfs-host-libzip-dir) -c $< -o $@

$(O)/utils/zipfs/zipfs-selftest: $(O)/utils/zipfs/zipfs-selftest.c.o $(zipfs-host-libzip-objects)
	@mkdir -p $(@D)
	@$(HOSTCC) -O2 -g $(zipfs-host-libzip-objects) $< -lz -o $@

zipfs-host-test: $(O)/utils/zipfs/zipfs-selftest
	@$<
