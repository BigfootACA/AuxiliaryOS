target-kernel-uefi-providers-rng += $(O)/kernel/uefi/providers/rng/rng.c.o
target-kernel-uefi-providers-rng += $(O)/kernel/uefi/providers/rng/drbg.c.o
target-kernel-uefi-providers-rng += $(O)/kernel/uefi/providers/rng/rndr.c.o
target-kernel-uefi-providers += $(target-kernel-uefi-providers-rng)

$(O)/kernel/uefi/providers/rng/drbg.c.o: $(TOPDIR)/kernel/uefi/providers/rng/drbg.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/aes/aes-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(crypto-aes-flags) -MMD -c $< -o $@
