crypto-sae-flags := -I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library \
	-I$(shell $(CC) -print-file-name=include) -I$(TOPDIR)/kernel/drivers/crypt/crypto \
	-DMBEDTLS_CONFIG_FILE='"ecdh-config.h"' -U__ARM_NEON -U__ARM_NEON__
ifeq ($(ARCH),arm64)
crypto-sae-flags += -mgeneral-regs-only
endif
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/sae/core.c.o

$(O)/kernel/drivers/crypt/crypto/sae/%.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/sae/%.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/sae/Makefile $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-sae-flags) -MMD -c $< -o $@
