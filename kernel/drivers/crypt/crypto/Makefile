include $(if $(CONFIG_CRYPTO_QCOM_QCE),$(TOPDIR)/kernel/drivers/crypt/crypto/qcom-qce/Makefile)
include $(if $(CONFIG_CRYPTO_SUN8I_CE),$(TOPDIR)/kernel/drivers/crypt/crypto/sun8i-ce/Makefile)
include $(if $(CONFIG_CRYPTO_ROCKCHIP),$(TOPDIR)/kernel/drivers/crypt/crypto/rockchip-rk3288/Makefile)
include $(TOPDIR)/kernel/drivers/crypt/crypto/hash/Makefile
include $(TOPDIR)/kernel/drivers/crypt/crypto/aes/Makefile
include $(TOPDIR)/kernel/drivers/crypt/crypto/sae/Makefile

target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/core.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/simd.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/kdf.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/rsn.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/bignum.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/bignum_core.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/bignum_mod.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/bignum_mod_raw.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/ecp.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/ecp_curves.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/ecdh.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/platform_util.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/virtio-crypto.c.o
target-kernel-drivers-crypt-crypto += $(if $(CONFIG_CRYPTO_ROCKCHIP),$(O)/kernel/drivers/crypt/crypto/rockchip-rk3288/builtin.a)
$(O)/kernel/drivers/crypt/crypto/builtin.a: $(target-kernel-drivers-crypt-crypto)
target-kernel-drivers-crypt += $(O)/kernel/drivers/crypt/crypto/builtin.a

$(O)/kernel/drivers/crypt/crypto/ecdh.c.o: $(TOPDIR)/kernel/drivers/crypt/crypto/ecdh.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/ecdh-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) \
		-I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library \
		-I$(shell $(CC) -print-file-name=include) -U__ARM_NEON -U__ARM_NEON__ \
		-I$(TOPDIR)/kernel/drivers/crypt/crypto -DMBEDTLS_CONFIG_FILE='"ecdh-config.h"' \
		-MMD -c $< -o $@

$(O)/kernel/drivers/crypt/crypto/ecdh-mbedtls/%.c.o: $(TOPDIR)/libs/mbedtls/library/%.c \
	$(TOPDIR)/kernel/drivers/crypt/crypto/ecdh-config.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) \
		-I$(TOPDIR)/libs/mbedtls/include -I$(TOPDIR)/libs/mbedtls/library \
		-I$(shell $(CC) -print-file-name=include) -U__ARM_NEON -U__ARM_NEON__ \
		-I$(TOPDIR)/kernel/drivers/crypt/crypto -DMBEDTLS_CONFIG_FILE='"ecdh-config.h"' \
		-MMD -c $< -o $@
