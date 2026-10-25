include $(TOPDIR)/kernel/drivers/crypt/crypto/qcom-qce/Makefile
include $(TOPDIR)/kernel/drivers/crypt/crypto/sun8i-ce/Makefile
include $(TOPDIR)/kernel/drivers/crypt/crypto/rockchip-rk3288/Makefile
include $(TOPDIR)/kernel/drivers/crypt/crypto/hash/Makefile
include $(TOPDIR)/kernel/drivers/crypt/crypto/aes/Makefile

target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/core.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/simd.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/kdf.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/virtio-crypto.c.o
target-kernel-drivers-crypt-crypto += $(O)/kernel/drivers/crypt/crypto/rockchip-rk3288/builtin.a
$(O)/kernel/drivers/crypt/crypto/builtin.a: $(target-kernel-drivers-crypt-crypto)
target-kernel-drivers-crypt += $(O)/kernel/drivers/crypt/crypto/builtin.a
