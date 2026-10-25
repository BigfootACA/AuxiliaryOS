crypto-aes-flags := -I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library \
	-I$(TOPDIR)/kernel/drivers/crypt/crypto/aes -DMBEDTLS_CONFIG_FILE='"aes-config.h"' \
	-U__ARM_NEON -U__ARM_NEON__
ifeq ($(ARCH),arm64)
crypto-aes-flags += -mgeneral-regs-only
endif
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/core.c.o
ifeq ($(ARCH),arm64)
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/arm64-ce.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/arm64-dispatch.c.o
endif
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/aes.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/ccm.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/gcm.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/block_cipher.c.o
ifeq ($(ARCH),arm64)
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/aesce.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/arm64-ce-hash.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/ce-sha256.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/ce-sha1.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/ce-sha512.c.o
endif
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/constant_time.c.o

$(O)/kernel/drivers/crypt/crypto/aes/core.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/aes/core.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/aes/aes-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
		$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-aes-flags) -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/arm64-dispatch.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/aes/arm64-dispatch.c \
	$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) -mgeneral-regs-only -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/arm64-ce.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/aes/arm64-ce.c \
		$(O)/include/config.h $(build-options-stamp)
		@mkdir -p $(@D)
		$(CC) $(default-incs) $(default-ccflags) $(default-cflags) \
			-march=armv8-a+crypto -I$(TOPDIR)/libs/mbedtls/include \
			-I$(shell $(CC) -print-file-name=include) \
			-I$(TOPDIR)/libs/mbedtls/library -I$(TOPDIR)/kernel/drivers/crypt/crypto/aes \
		-DMBEDTLS_CONFIG_FILE='"aes-config.h"' \
		-Wno-unused-parameter -Wno-missing-braces -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/mbedtls/%.c.o: $(TOPDIR)/libs/mbedtls/library/%.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/aes/aes-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-aes-flags) -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/mbedtls/aesce.c.o: $(TOPDIR)/libs/mbedtls/library/aesce.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/aes/aes-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) -march=armv8-a+crypto \
		-I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library -I$(shell $(CC) -print-file-name=include) \
		-I$(TOPDIR)/kernel/drivers/crypt/crypto/aes -DMBEDTLS_CONFIG_FILE='"aes-config.h"' -DMBEDTLS_AESCE_C \
		-DMBEDTLS_AES_USE_HARDWARE_ONLY -Wno-unused-parameter -Wno-missing-braces -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/arm64-ce-hash.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/aes/arm64-ce-hash.c \
	$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) -march=armv8-a+crypto \
		-I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library -I$(shell $(CC) -print-file-name=include) \
		-I$(TOPDIR)/kernel/drivers/crypt/crypto/hash -DMBEDTLS_CONFIG_FILE='"hash-config.h"' \
		-Wno-unused-parameter -Wno-missing-braces -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/mbedtls/ce-sha1.c.o: $(TOPDIR)/libs/mbedtls/library/sha1.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/hash/hash-config.h $(TOPDIR)/kernel/drivers/crypt/crypto/aes/Makefile \
	$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-hash-library-flags) \
		-DMBEDTLS_SHA1_PROCESS_ALT -Dmbedtls_sha1_init=ce_sha1_init -Dmbedtls_sha1_free=ce_sha1_free \
		-Dmbedtls_sha1_clone=ce_sha1_clone -Dmbedtls_sha1_starts=ce_sha1_starts \
		-Dmbedtls_sha1_update=ce_sha1_update -Dmbedtls_sha1_finish=ce_sha1_finish \
		-Dmbedtls_sha1=ce_sha1 -Dmbedtls_internal_sha1_process=ce_internal_sha1_process \
		-MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/mbedtls/ce-sha256.c.o: $(TOPDIR)/libs/mbedtls/library/sha256.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/hash/hash-config.h $(TOPDIR)/kernel/drivers/crypt/crypto/aes/Makefile \
	$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) -march=armv8-a+crypto \
		-I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library -I$(shell $(CC) -print-file-name=include) \
		-I$(TOPDIR)/kernel/drivers/crypt/crypto/hash -DMBEDTLS_CONFIG_FILE='"hash-config.h"' \
		-DMBEDTLS_SHA256_USE_ARMV8_A_CRYPTO_ONLY \
		-Dmbedtls_sha256_init=ce_sha256_init -Dmbedtls_sha256_free=ce_sha256_free \
		-Dmbedtls_sha256_clone=ce_sha256_clone \
		-Dmbedtls_sha256_starts=ce_sha256_starts -Dmbedtls_sha256_update=ce_sha256_update \
		-Dmbedtls_sha256_finish=ce_sha256_finish -Dmbedtls_sha256=ce_sha256 \
		-Dmbedtls_sha256_self_test=ce_sha256_self_test \
		-Dmbedtls_internal_sha256_process=ce_internal_sha256_process \
		-Dmbedtls_internal_sha256_process_many=ce_internal_sha256_process_many \
		-Wno-unused-parameter -Wno-missing-braces \
		-MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/mbedtls/ce-sha512.c.o: $(TOPDIR)/libs/mbedtls/library/sha512.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/hash/hash-config.h $(TOPDIR)/kernel/drivers/crypt/crypto/aes/Makefile \
	$(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) -march=armv8.2-a+sha3 \
		-I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library -I$(shell $(CC) -print-file-name=include) \
		-I$(TOPDIR)/kernel/drivers/crypt/crypto/hash -DMBEDTLS_CONFIG_FILE='"hash-config.h"' \
		-DMBEDTLS_SHA512_USE_A64_CRYPTO_ONLY \
		-Dmbedtls_sha512_init=ce_sha512_init -Dmbedtls_sha512_free=ce_sha512_free \
		-Dmbedtls_sha512_clone=ce_sha512_clone \
		-Dmbedtls_sha512_starts=ce_sha512_starts -Dmbedtls_sha512_update=ce_sha512_update \
		-Dmbedtls_sha512_finish=ce_sha512_finish -Dmbedtls_sha512=ce_sha512 \
		-Dmbedtls_sha512_self_test=ce_sha512_self_test \
		-Dmbedtls_internal_sha512_process=ce_internal_sha512_process \
		-Dmbedtls_internal_sha512_process_many=ce_internal_sha512_process_many \
		-Wno-unused-parameter -Wno-missing-braces \
		-MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/builtin.a: $(target-kernel-drivers-crypt-crypto-aes)
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/aes/builtin.a
