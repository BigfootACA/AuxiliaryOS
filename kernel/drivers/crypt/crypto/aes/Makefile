crypto-aes-flags := -I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library \
	-I$(TOPDIR)/kernel/drivers/crypt/crypto/aes -DMBEDTLS_CONFIG_FILE='"aes-config.h"' \
	-U__ARM_NEON -U__ARM_NEON__
ifeq ($(ARCH),arm64)
crypto-aes-flags += -mgeneral-regs-only
endif
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/core.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/aes.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/ccm.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/gcm.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/block_cipher.c.o
target-kernel-drivers-crypt-crypto-aes += $(O)/kernel/drivers/crypt/crypto/aes/mbedtls/constant_time.c.o

$(O)/kernel/drivers/crypt/crypto/aes/core.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/aes/core.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/aes/aes-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
		$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-aes-flags) -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/mbedtls/%.c.o: $(TOPDIR)/libs/mbedtls/library/%.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/aes/aes-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-aes-flags) -MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/aes/builtin.a: $(target-kernel-drivers-crypt-crypto-aes)
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/aes/builtin.a
