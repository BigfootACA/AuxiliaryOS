crypto-hash-library-flags := $(mbedtls-upstream-includes) \
	-I$(TOPDIR)/kernel/drivers/crypt/crypto/hash -DMBEDTLS_CONFIG_FILE='"hash-config.h"' \
	-U__ARM_NEON -U__ARM_NEON__ -Wno-error=unused-function
ifeq ($(ARCH),arm64)
crypto-hash-library-flags += -mgeneral-regs-only
endif
target-kernel-drivers-crypt-crypto-hash += $(O)/kernel/drivers/crypt/crypto/hash/hash.c.o
target-kernel-drivers-crypt-crypto-hash += $(O)/kernel/drivers/crypt/crypto/hash/blake2s.c.o
target-kernel-drivers-crypt-crypto-hash += $(O)/kernel/drivers/crypt/crypto/hash/mbedtls/md5.c.o
target-kernel-drivers-crypt-crypto-hash += $(O)/kernel/drivers/crypt/crypto/hash/mbedtls/sha1.c.o
target-kernel-drivers-crypt-crypto-hash += $(O)/kernel/drivers/crypt/crypto/hash/mbedtls/sha256.c.o
target-kernel-drivers-crypt-crypto-hash += $(O)/kernel/drivers/crypt/crypto/hash/mbedtls/sha512.c.o
target-kernel-drivers-crypt-crypto-hash += $(O)/kernel/drivers/crypt/crypto/hash/mbedtls/platform_util.c.o

$(O)/kernel/drivers/crypt/crypto/hash/hash.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/hash/hash.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/hash/hash-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-hash-library-flags) -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/hash/mbedtls/%.c.o: $(TOPDIR)/libs/mbedtls/upstream/library/%.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/hash/hash-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-hash-library-flags) -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/hash/builtin.a: $(target-kernel-drivers-crypt-crypto-hash)
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/hash/builtin.a
